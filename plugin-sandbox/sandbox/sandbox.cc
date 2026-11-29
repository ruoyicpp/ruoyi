// ============================================================================
// sandbox.cc — 沙箱角色实现（gen1/gen2 双层结构，见 sandbox.h）
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "sandbox.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/epoll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "../common/hmac.h"
#include "../common/http_msg.h"
#include "../common/json.h"
#include "../common/netutil.h"
#include "../common/ryerr.h"
#include "../common/rylog.h"
#include "../isolation/isolation.h"
#include "plugin_loader.h"
#include "token_verifier.h"

extern char** environ;

namespace sandbox {

namespace {

std::string selfExePath() {
    char buf[4096];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    buf[n] = '\0';
    return buf;
}

std::string envOr(const char* name, const std::string& def = "") {
    const char* v = std::getenv(name);
    return v != nullptr ? std::string(v) : def;
}

// X04：fd3 首包 = 2 字节大端端口 + SCM_RIGHTS(seccomp notify fd)。
// fd3 是 SOCK_STREAM socketpair，控制消息附着在这 2 字节上。
bool sendPortWithFd(uint16_t port_be, int notify_fd) {
    char cmsg_buf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg;
    std::memset(&msg, 0, sizeof(msg));
    struct iovec iov;
    iov.iov_base = &port_be;
    iov.iov_len = sizeof(port_be);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsg_buf;
    msg.msg_controllen = sizeof(cmsg_buf);
    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cmsg), &notify_fd, sizeof(int));
    ssize_t n = ::sendmsg(3, &msg, MSG_NOSIGNAL);
    return n == static_cast<ssize_t>(sizeof(port_be));
}

// ===========================================================================
// gen1：命名空间入口 + 看门（宿主直接 spawn 的子进程）
// ===========================================================================

volatile sig_atomic_t g_child_pid = 0;

void forwardSignalHandler(int) {
    // P06：宿主退出时给沙箱发 SIGHUP；gen1 负责转发给 gen2
    if (g_child_pid > 0) ::kill(g_child_pid, SIGHUP);
}

int runGen1(const std::string& plugin_id) {
    // 宿主可达性（S01 与转发链路的调和）：
    // socket 的 netns 在 socket() 时绑定，unshare(CLONE_NEWNET) 只影响
    // 之后新建的 socket。这里在进入新 netns 之前创建监听 socket，
    // 该 fd 留在宿主 netns 中，宿主 forwardToPlugin 仍可经
    // 127.0.0.1:{port} 连入；沙箱自身新建连接仍被锁在仅 lo 的新 netns。
    int lfd = -1;
    int port = 0;
    {
        std::string lerr;
        lfd = rynet::makeSandboxListenSocket(&port, lerr);
        if (lfd < 0) {
            std::fprintf(stderr, "[sandbox:%s] FATAL listen(pre-netns): %s\n",
                         plugin_id.c_str(), lerr.c_str());
            return 3;
        }
        // 清除 CLOEXEC：fd 需经 posix_spawn exec 传给 gen2（P03 端口仍由
        // gen2 经 fd3 回传，bind(0) 内核分配语义不变，A06/P04 不破）
        ::fcntl(lfd, F_SETFD, 0);
    }

    // 第 1 道闸门（A04 之首）：Namespace（契约 S01）
    // NEWPID 对调用者的子进程生效 → 真正的服务进程 gen2 在新 PID 空间中
    if (isolation::enterNamespaces() != 0) {
        std::fprintf(stderr,
                     "[sandbox:%s] FATAL enterNamespaces failed: %s "
                     "(需要 CAP_SYS_ADMIN，宿主请以 root 运行)\n",
                     plugin_id.c_str(), std::strerror(errno));
        return 3;
    }

    std::string exe = selfExePath();
    if (exe.empty()) {
        std::fprintf(stderr, "[sandbox:%s] FATAL readlink /proc/self/exe\n",
                     plugin_id.c_str());
        return 3;
    }

    // envp = 现有环境 + RUOYI_SB_INNER=1（gen2 标记）+ 继承的监听 fd
    std::vector<char*> envp;
    for (char** e = environ; *e != nullptr; ++e) envp.push_back(*e);
    std::string inner = "RUOYI_SB_INNER=1";
    std::string e_lfd = "RUOYI_SB_LISTEN_FD=" + std::to_string(lfd);
    envp.push_back(&inner[0]);
    envp.push_back(&e_lfd[0]);
    envp.push_back(nullptr);

    char* argv[] = {&exe[0], const_cast<char*>("__sandbox"), nullptr};

    posix_spawn_file_actions_t fa;
    ::posix_spawn_file_actions_init(&fa);
    // fd3（端口回传管道，P03）若存在则显式保留给 gen2
    if (::fcntl(3, F_GETFD) >= 0) {
        ::posix_spawn_file_actions_adddup2(&fa, 3, 3);
    }

    pid_t child = 0;
    int rc = ::posix_spawn(&child, exe.c_str(), &fa, nullptr, argv, envp.data());
    ::posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        std::fprintf(stderr, "[sandbox:%s] FATAL posix_spawn gen2: %s\n",
                     plugin_id.c_str(), std::strerror(rc));
        return 3;
    }
    g_child_pid = child;

    // 转发宿主的停止信号给 gen2（P06）
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = forwardSignalHandler;
    ::sigaction(SIGHUP, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGINT, &sa, nullptr);

    // 看门：等待 gen2 退出并镜像其退出码（宿主 waitpid 看到的是 gen1）
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
    g_child_pid = 0;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

// ===========================================================================
// gen2：真正的沙箱服务进程（新 PID 空间中的 PID 1）
// ===========================================================================

volatile sig_atomic_t g_stop_flag = 0;

void stopSignalHandler(int) { g_stop_flag = 1; }

// Q01-Q05：fd3 握手后复用为 RYP2 错误信封上报通道（宿主侧异步解析）。
// 只在有 fd3 时写；standalone 调试模式静默。
void reportError(uint16_t code, const std::string& trace_id,
                 const std::string& payload_json) {
    if (::fcntl(3, F_GETFD) < 0) return;
    std::string env = ryerr::encode(code, 0, trace_id, payload_json);
    (void)rynet::writeFully(3, env.data(), env.size());
}

// F17：伪造/越权连接计数——连续 3 次凭证不符 → 停机（本机入侵信号）

// 单连接请求处理（F17 SO_PEERCRED → K05 Token 校验 → A01-f 就绪检查）
void handleConnection(int cfd, TokenVerifier& verifier, PluginLoader& loader,
                      const std::string& plugin_id) {
    // Transport is AF_INET loopback, not AF_UNIX: SO_PEERCRED cannot
    // authenticate its peer PID/UID. Authenticate every business request with
    // the generation-bound SandboxToken below. Rejected unauthenticated
    // requests must never become a remote stop command.
    rynet::setTimeouts(cfd, 10);
    ryhttp::Request req;
    std::string err;
    if (!ryhttp::readRequest(cfd, req, err)) {
        if (err == "body_too_large") {
            ryhttp::writeResponse(
                cfd, ryhttp::Response::json(
                         413, "{\"code\":413,\"msg\":\"payload too large\"}"));
        }
        ::close(cfd);
        return;
    }

    std::string trace_id = req.header("X-Trace-Id");
    if (trace_id.empty()) trace_id = rycrypto::randomHex(8);

    auto reply = [&](int status, std::string body) {
        ryhttp::writeResponse(cfd, ryhttp::Response::json(status, std::move(body)));
    };

    // 存活探针（07 文档第 1 步验收 1.4）：不需要 Token
    if (req.method == "GET" && req.path == "/health") {
        reply(200, std::string("{\"plugin\":\"") + plugin_id +
                       "\",\"status\":\"ok\",\"gen\":" +
                       std::to_string(verifier.gen()) + ",\"ready\":" +
                       (loader.ready() ? "true" : "false") + "}");
        rylog::emit(stdout, "INFO", plugin_id, trace_id,
                    "GET /health 200 (liveness)");
        ::close(cfd);
        return;
    }

    // K05 / C16：其余请求必须携带合法 X-Sandbox-Token
    std::string token = req.header("X-Sandbox-Token");
    if (!verifier.verify(token)) {
        reply(401, "{\"code\":401,\"msg\":\"invalid or missing X-Sandbox-Token\"}");
        rylog::emit(stdout, "WARN", plugin_id, trace_id,
                    req.method + " " + req.path + " 401 token rejected");
        reportError(ryerr::kPluginBadArg, trace_id,
                    "{\"reason\":\"token rejected\",\"path\":\"" + req.path + "\"}");
        ::close(cfd);
        return;
    }

    // A01-f：插件停止中/已停止 → 503，不要发请求过来
    if (!loader.ready()) {
        reply(503, "{\"code\":1004,\"msg\":\"plugin not running\"}");
        rylog::emit(stdout, "WARN", plugin_id, trace_id,
                    req.method + " " + req.path + " 503 not ready");
        reportError(ryerr::kPluginNotRunning, trace_id,
                    "{\"path\":\"" + req.path + "\"}");
        ::close(cfd);
        return;
    }

    // 组装 ABI 请求（网关注入的身份头 → 只读字段）
    std::string uid = req.header("X-Ruoyi-Uid");
    std::string roles = req.header("X-Ruoyi-Roles");
    std::string dept = req.header("X-Ruoyi-Dept");
    ry_http_request areq;
    std::memset(&areq, 0, sizeof(areq));
    areq.method = req.method.c_str();
    areq.path = req.path.c_str();
    areq.query = req.query.empty() ? nullptr : req.query.c_str();
    areq.body = req.body.empty() ? nullptr : req.body.c_str();
    areq.body_len = req.body.size();
    areq.uid = uid.empty() ? nullptr : uid.c_str();
    areq.roles = roles.empty() ? nullptr : roles.c_str();
    areq.dept = dept.empty() ? nullptr : dept.c_str();
    areq.trace_id = trace_id.c_str();

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    DispatchResult dr = loader.dispatch(req.method, req.path, areq);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long dur_ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;

    if (!dr.matched) {
        reply(404, "{\"code\":404,\"msg\":\"no such plugin route\"}");
        rylog::emit(stdout, "INFO", plugin_id, trace_id,
                    req.method + " " + req.path + " 404 " + std::to_string(dur_ms) + "ms");
        ::close(cfd);
        return;
    }

    ryhttp::Response resp;
    resp.status = dr.status;
    resp.body = std::move(dr.body);
    resp.content_type = dr.content_type;
    ryhttp::writeResponse(cfd, resp);
    // Q03/Q05：5xx 走 RYP2 信封上报宿主（插件错 1xxx 计入插件错误率）
    if (dr.status >= 500) {
        reportError(static_cast<uint16_t>(1000 + (dr.status >= 1000 ? dr.status - 1000 : dr.status)),
                    trace_id,
                    "{\"status\":" + std::to_string(dr.status) +
                        ",\"path\":\"" + req.path + "\"}");
    }

    // 审计行（契约 J05 字段子集，完整审计留待阶段 6）
    rylog::emit(stdout, "INFO", plugin_id, trace_id,
                req.method + " " + req.path + " " + std::to_string(dr.status) +
                    " " + std::to_string(dur_ms) + "ms uid=" + uid);
    ::close(cfd);
}

// fd3 反向命令通道（规范 §2⑦ 热重启触发）：
// 宿主经 ctl_fd 写一行文本命令，沙箱执行后把结果以 RYP2 信封回写。
//   RELOAD <reason>   → plugin_reload（A01-g 七步）
//   QUIT              → 优雅退出（等价 SIGHUP）
// 与沙箱→宿主方向的 RYP2 信封共用同一 socketpair（全双工，无冲突）。
std::string g_ctl_rbuf;

void handleCtlData(PluginLoader& loader, const std::string& plugin_id) {
    char buf[1024];
    ssize_t n = ::read(3, buf, sizeof(buf));
    if (n <= 0) { g_stop_flag = 1; return; }  // 宿主关闭 → 视为停止
    g_ctl_rbuf.append(buf, static_cast<size_t>(n));
    // 宿主命令最长不足 600B；无换行超长输入不能无限累积。
    if (g_ctl_rbuf.size() > 4096) { g_stop_flag = 1; return; }
    for (;;) {
        size_t nl = g_ctl_rbuf.find('\n');
        if (nl == std::string::npos) break;
        std::string line = g_ctl_rbuf.substr(0, nl);
        g_ctl_rbuf.erase(0, nl + 1);
        if (line.rfind("RELOAD ", 0) == 0 || line.rfind("RELOAD_ID ", 0) == 0) {
            std::string operation_id;
            std::string reason;
            if (line.rfind("RELOAD_ID ", 0) == 0) {
                size_t sep = line.find(' ', 10);
                if (sep == std::string::npos) continue;
                operation_id = line.substr(10, sep - 10);
                if (operation_id.empty() || operation_id.size() > 64) continue;
                bool hex = true;
                for (unsigned char c : operation_id)
                    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                          (c >= 'A' && c <= 'F'))) hex = false;
                if (!hex) continue;
                reason = line.substr(sep + 1);
            } else {
                reason = line.substr(7);
            }
            if (reason.size() > 512 || reason.find('\r') != std::string::npos ||
                reason.find('\0') != std::string::npos) continue;
            std::string report;
            int rc = loader.reload(reason.c_str(), &report);
            rylog::emit(stdout, rc == 0 ? "INFO" : "ERROR", plugin_id, "",
                        "ctl RELOAD reason=" + reason +
                            " rc=" + std::to_string(rc) +
                            " report=" + report);
            auto payload = ryjson::Value::makeObject();
            payload.set("op", ryjson::Value::makeString("reload"));
            if (!operation_id.empty())
                payload.set("operation_id", ryjson::Value::makeString(operation_id));
            payload.set("rc", ryjson::Value::makeNumber(rc));
            ryjson::Value report_json;
            if (!report.empty() && !ryjson::parse(report, report_json))
                report_json = ryjson::Value::makeString(report);
            payload.set("report", std::move(report_json));
            reportError(0, "", ryjson::dump(payload));
        } else if (line == "QUIT") {
            g_stop_flag = 1;
        } else if (line == "LIMITS") {
            // Z33：插件自述阈值 → RYP2 信封回宿主做 declared/observed 比对
            std::string lj = loader.getLimitsJson();
            ryjson::Value payload;
            payload.set("op", ryjson::Value::makeString("limits"));
            ryjson::Value lv;
            if (!lj.empty() && ryjson::parse(lj, lv))
                payload.set("limits", std::move(lv));
            else
                payload.set("limits", ryjson::Value::makeString(lj));
            reportError(0, "", ryjson::dump(payload));
        }
    }
}

int runGen2() {
    // gen1 is the host's kill target. Do not orphan namespace PID1 if it dies.
    if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) return 4;
    const std::string plugin_id = envOr("RUOYI_SB_PLUGIN_ID", "unknown");

    // PID 1 特殊性：未装处理器的信号会被忽略 → 先装处理器（P06 优雅退出依赖它）
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = stopSignalHandler;
    ::sigaction(SIGHUP, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGINT, &sa, nullptr);
    struct sigaction ign;
    std::memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    ::sigaction(SIGPIPE, &ign, nullptr);

    // Namespace 配套（S01）：独立 hostname + 仅回环网络。需要 root，必须在
    // setuid 之前。失败即终止 —— 隔离不完整不运行（X05 精神）。
    if (isolation::setupNetnsIdentity(plugin_id) != 0) {
        std::fprintf(stderr, "[sandbox:%s] FATAL setupNetnsIdentity: %s\n",
                     plugin_id.c_str(), std::strerror(errno));
        return 4;
    }

    // P04 / W09 / A06：只绑 127.0.0.1，端口 bind(0) 由内核分配。
    // 优先采用 gen1 在 unshare 前创建、经 exec 继承的监听 fd ——
    // 该 socket 位于宿主 netns，宿主 forwardToPlugin 才能连入
    // （S01 新 netns 仅 lo，两 loopback 不互通）。
    // 该 socket 创建于 seccomp 之前，无需担心白名单；
    // standalone 模式（无继承 fd）回退为自建。
    int port = 0;
    int lfd = -1;
    {
        std::string fd_env = envOr("RUOYI_SB_LISTEN_FD");
        if (!fd_env.empty()) {
            int cand = std::atoi(fd_env.c_str());
            struct sockaddr_in actual;
            socklen_t alen = sizeof(actual);
            if (cand >= 0 &&
                ::getsockname(cand, reinterpret_cast<struct sockaddr*>(&actual),
                              &alen) == 0) {
                lfd = cand;
                port = ntohs(actual.sin_port);
            }
        }
    }
    if (lfd < 0) {
        std::string lerr;
        lfd = rynet::makeSandboxListenSocket(&port, lerr);
        if (lfd < 0) {
            std::fprintf(stderr, "[sandbox:%s] FATAL listen: %s\n",
                         plugin_id.c_str(), lerr.c_str());
            return 7;
        }
    }

    // A04 顺序：setuid → seccomp → Landlock → rlimit
    // X04：fd3 存在（宿主托管模式）时 connect → USER_NOTIF，
    // notify fd 随端口字节 SCM_RIGHTS 移交宿主 ConnectProxy；
    // standalone（无 fd3）不启用 NOTIF，避免无人应答导致 connect 挂死。
    bool has_fd3 = ::fcntl(3, F_GETFD) >= 0;
    isolation::PostExecConfig icfg;
    icfg.user = envOr("RUOYI_SB_USER", "auto");
    icfg.plugin_id = plugin_id;
    icfg.data_dir = envOr("RUOYI_SB_DATA_DIR");
    icfg.so_path = envOr("RUOYI_SB_SO");
    std::string iso_err;
    isolation::ActualIsolation actual;
    int seccomp_notify_fd = -1;
    if (isolation::applyPostExecIsolation(icfg, iso_err, has_fd3,
                                          &seccomp_notify_fd, &actual) != 0) {
        std::fprintf(stderr, "[sandbox:%s] FATAL isolation: %s\n",
                     plugin_id.c_str(), iso_err.c_str());
        return 5;
    }

    if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) return 5;

    // K05：Token 校验器（secret/gen/token 均由宿主经环境变量注入，A03）
    TokenVerifier verifier;
    std::string verr;
    if (!verifier.loadFromEnv(verr)) {
        std::fprintf(stderr, "[sandbox:%s] FATAL token verifier: %s\n",
                     plugin_id.c_str(), verr.c_str());
        return 6;
    }

    // Trusted bootstrap: port+rights then versioned isolation, before dlopen.
    uint16_t port_be = htons(static_cast<uint16_t>(port));
    if (has_fd3) {
        bool ok;
        if (seccomp_notify_fd >= 0) {
            // X04：2 字节端口 + SCM_RIGHTS(notify_fd) 一次 sendmsg 移交宿主
            ok = sendPortWithFd(port_be, seccomp_notify_fd);
            ::close(seccomp_notify_fd);  // 移交后本地副本关闭
        } else {
            ok = rynet::writeFully(
                3, reinterpret_cast<const char*>(&port_be), 2);
        }
        if (!ok) {
            std::fprintf(stderr, "[sandbox:%s] FATAL fd3 write: %s\n",
                         plugin_id.c_str(), std::strerror(errno));
            return 7;
        }
    } else {
        std::fprintf(stdout, "[sandbox:%s] standalone mode, port=%d\n",
                     plugin_id.c_str(), port);
        std::fflush(stdout);
    }

    if (has_fd3) {
        auto report = ryjson::Value::makeObject();
        report.set("op", ryjson::Value::makeString("isolation"));
        report.set("version", ryjson::Value::makeNumber(actual.version));
        report.set("plugin_id", ryjson::Value::makeString(plugin_id));
        report.set("gen", ryjson::Value::makeNumber(verifier.gen()));
        report.set("tier", ryjson::Value::makeNumber(actual.tier));
        report.set("namespaces", ryjson::Value::makeBool(true));
        report.set("setuid", ryjson::Value::makeBool(actual.setuid));
        report.set("seccomp", ryjson::Value::makeBool(actual.seccomp));
        report.set("landlock", ryjson::Value::makeBool(actual.landlock));
        report.set("chroot", ryjson::Value::makeBool(actual.chroot));
        report.set("rlimit", ryjson::Value::makeBool(actual.rlimit));
        const std::string frame = ryerr::encode(0, 0, "", ryjson::dump(report));
        if (!rynet::writeFully(3, frame.data(), frame.size())) return 7;
        // Host commits actual tier before plugin_start can issue DB requests.
        // EOF/reject never proceeds to dlopen; host handshake deadline bounds wait.
        char ack = 0;
        ssize_t n;
        do { n = ::read(3, &ack, 1); } while (n < 0 && errno == EINTR);
        if (n != 1 || ack != 'I') return 7;
    }

    // 加载插件（W02：dlopen 只发生在沙箱内）
    PluginLoader loader;
    loader.setGen(verifier.gen());
    std::string so_path = envOr("RUOYI_SB_SO");
    std::string perr;
    // ABI v1.2：manifest.json 与 .so 同目录，透传给 plugin_load(st, manifest)
    std::string manifest_json;
    {
        std::string mpath = so_path;
        size_t slash = mpath.find_last_of('/');
        mpath = (slash == std::string::npos ? "." : mpath.substr(0, slash)) +
                "/manifest.json";
        if (FILE* f = std::fopen(mpath.c_str(), "rb")) {
            char buf[16384];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
                manifest_json.append(buf, n);
            std::fclose(f);
        }
    }
    if (so_path.empty() ||
        !loader.start(so_path, plugin_id, manifest_json, perr)) {
        rylog::emit(stdout, "FATAL", plugin_id, "",
                    "plugin start failed: " + (perr.empty() ? std::string("RUOYI_SB_SO not set") : perr));
        return 8;
    }
    bool ready = false;
    for (int attempt = 0; attempt <= 100; ++attempt) {
        if (loader.ready()) { ready = true; break; }
        if (g_stop_flag || attempt == 100) break;
        struct timespec delay = {0, 10 * 1000 * 1000};
        ::nanosleep(&delay, nullptr);
    }
    if (!ready) {
        rylog::emit(stdout, "FATAL", plugin_id, "",
                    "plugin_is_ready did not become 0 within 1000ms after start");
        loader.stopAndUnload(1);
        return 8;
    }
    rylog::emit(stdout, "INFO", plugin_id, "",
                "sandbox ready, port=" + std::to_string(port) +
                    " gen=" + std::to_string(verifier.gen()));

    if (has_fd3) {
        auto report = ryjson::Value::makeObject();
        report.set("op", ryjson::Value::makeString("ready"));
        report.set("version", ryjson::Value::makeNumber(1));
        report.set("plugin_id", ryjson::Value::makeString(plugin_id));
        report.set("gen", ryjson::Value::makeNumber(verifier.gen()));
        const auto frame = ryerr::encode(0, 0, "", ryjson::dump(report));
        if (!rynet::writeFully(3, frame.data(), frame.size())) return 7;
    }

    // 单线程服务循环（设计使然；rlimit NPROC=64 + seccomp clone 掩码
    // 双保险禁 fork/线程扩张，Z03）。
    // 用 epoll（X01 白名单内）而非 poll：契约基线只列 epoll_*。
    int epfd = ::epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) {
        std::fprintf(stderr, "[sandbox:%s] FATAL epoll_create1: %s\n",
                     plugin_id.c_str(), std::strerror(errno));
        return 9;
    }
    struct epoll_event ev;
    std::memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.fd = lfd;
    if (::epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &ev) != 0) {
        std::fprintf(stderr, "[sandbox:%s] FATAL epoll_ctl: %s\n",
                     plugin_id.c_str(), std::strerror(errno));
        return 9;
    }
    // fd3 命令通道（有 fd3 时才挂；standalone 调试模式跳过）
    bool has_ctl = (::fcntl(3, F_GETFD) >= 0);
    if (has_ctl) {
        ev.data.fd = 3;
        if (::epoll_ctl(epfd, EPOLL_CTL_ADD, 3, &ev) != 0) has_ctl = false;
    }
    while (!g_stop_flag) {
        struct epoll_event out[2];
        int n = ::epoll_wait(epfd, out, 2, 500);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < n; ++i) {
            if (out[i].data.fd == 3) {
                handleCtlData(loader, plugin_id);
                continue;
            }
            int cfd = ::accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC);
            if (cfd < 0) {
                if (errno == EINTR || errno == ECONNABORTED) continue;
                g_stop_flag = 1;
                break;
            }
            handleConnection(cfd, verifier, loader, plugin_id);
        }
    }
    ::close(epfd);

    // stop(0) is not reentrant: host supervises a 3s deadline then kills.
    // Never invoke force concurrently with a blocked stop(0).
    rylog::emit(stdout, "INFO", plugin_id, "", "sandbox stopping (signal)");
    ::close(lfd);
    loader.stopAndUnload(0);
    return 0;
}

}  // namespace

int runSandbox() {
    // RUOYI_SB_INNER=1 由 gen1 注入：区分“命名空间入口进程”与“服务进程”
    if (envOr("RUOYI_SB_INNER") != "1") {
        return runGen1(envOr("RUOYI_SB_PLUGIN_ID", "unknown"));
    }
    return runGen2();
}

}  // namespace sandbox
