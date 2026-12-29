// Linux-only abnormal-path regression for the sandbox lifecycle.
// argv[1] must be an absolute path to the already-built ruoyi_hello_plugin .so.
// Covers: duplicate lifecycle ops, crash (SIGKILL) auto-restart with backoff,
// stale-generation token rejection, and receipt invalidation across generations.
#include "../ruoyi_sandbox.h"
#include "../common/hmac.h"
#include "signed_fixture.h"
#include "../common/json.h"
#include "../supervisor/cache_proxy.h"
#include "../supervisor/plugin_catalog.h"

#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

class TempTree {
public:
    TempTree() {
        char pattern[] = "/tmp/ruoyi-sandbox-abnormal-XXXXXX";
        char* p = ::mkdtemp(pattern);
        require(p != nullptr, "mkdtemp failed: " + std::string(std::strerror(errno)));
        path_ = p;
    }
    ~TempTree() {
        std::error_code ec;
        fs::remove_all(path_, ec);
        if (ec) std::cerr << "cleanup failed for " << path_ << ": " << ec.message() << '\n';
    }
    const fs::path& path() const { return path_; }
private:
    fs::path path_;
};

void writeFile(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    require(!out.fail(), "write failed: " + path.string());
}

std::string makeManifest() {
    return R"({"id":"hello","version":"1.0.0","abi_version":"1","sdk_version":"1.2","schema_version":"0","requires":[],"tables":[],"shared_tables":[],"shared_tables_provide":[],"ops_interface":{"load":1,"start":1,"stop":1,"unload":1,"is_ready":1,"get_limits":1,"reload":1},"resources":{"memory_mb":512,"cpu_seconds":55,"db_pool_size":0,"table_count":0,"qps":50,"max_body_mb":8},"reloadable_keys":["qps"],"routes":[{"method":"GET","path":"/greet","auth":"permission","perm":"plugin:hello:use","qps":50},{"method":"POST","path":"/echo","auth":"permission","perm":"plugin:hello:use","qps":50},{"method":"GET","path":"/admin","auth":"permission","perm":"plugin:hello:admin","qps":50},{"method":"POST","path":"/stress","auth":"permission","perm":"plugin:hello:use","qps":50}]})";
}

ryjson::Value record(supervisor::SandboxManager& manager) {
    ryjson::Value status;
    const auto raw = manager.statusJson();
    require(ryjson::parse(raw, status) && status.isArray(), "invalid status: " + raw);
    for (const auto& item : status.arr) {
        const auto* id = item.find("id");
        if (id && id->getString() == "hello") return item;
    }
    throw std::runtime_error("hello missing from status: " + raw);
}

long number(const ryjson::Value& value, const char* key) {
    const auto* field = value.find(key);
    require(field && field->isNumber(), std::string("missing numeric field: ") + key);
    return field->getInt();
}

std::string state(const ryjson::Value& value) {
    const auto* field = value.find("state");
    require(field && field->isString(), "missing state");
    return field->getString();
}

// Unlike the happy-path poll, this tolerates Backoff/Failed/Draining so crash
// transitions can be observed instead of aborting on first sight.
template<class Predicate>
ryjson::Value pollAny(supervisor::SandboxManager& manager, const char* what,
                      Predicate done, int timeout_ms = 25000) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    do {
        auto current = record(manager);
        if (done(current)) return current;
        std::this_thread::sleep_for(25ms);
    } while (Clock::now() < deadline);
    throw std::runtime_error(std::string("timeout waiting for ") + what +
                             ": " + manager.statusJson());
}

struct Runtime {
    supervisor::LogCollector collector;
    supervisor::CacheProxy cache;
    supervisor::SandboxManager manager;
    Runtime(const std::string& secret, const fs::path& root)
        : collector((root / "logs").string()),
          manager(secret, (root / "data").string(), collector) {}
    ~Runtime() {
        manager.shutdownAll();
        manager.stopReaper();
        const auto deadline = Clock::now() + 2s;
        for (;;) {
            int status = 0;
            const pid_t pid = ::waitpid(-1, &status, WNOHANG);
            if (pid > 0 || (pid < 0 && errno == EINTR)) continue;
            if (pid < 0 && errno == ECHILD) break;
            if (Clock::now() >= deadline) break;
            std::this_thread::sleep_for(10ms);
        }
        cache.stop();
        collector.stop();
    }
};

// Minimal HTTP/1.0 client: returns body or throws. Used to prove the sandbox
// itself enforces X-Sandbox-Token (the host gateway is bypassed here).
std::string rawHttp(int port, const std::string& token) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    require(fd >= 0, "socket failed");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    require(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0,
            "connect to sandbox port failed");
    std::string req = "GET /greet HTTP/1.0\r\nHost: localhost\r\n";
    if (!token.empty()) req += "X-Sandbox-Token: " + token + "\r\n";
    req += "X-Ruoyi-Uid: 1\r\n\r\n";
    require(::write(fd, req.data(), req.size()) == static_cast<ssize_t>(req.size()),
            "http write failed");
    std::string out;
    char buf[4096];
    for (;;) {
        pollfd pfd{fd, POLLIN, 0};
        int pr = ::poll(&pfd, 1, 5000);
        if (pr <= 0) break;
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() > 65536) break;
    }
    ::close(fd);
    return out;
}

void exercise(const fs::path& root, const std::string& secret) {
    Runtime runtime(secret, root);
    auto& manager = runtime.manager;
    supervisor::PluginCatalog catalog((root / "plugins").string(), secret);
    std::string error;
    require(catalog.scan(error), "catalog scan failed: " + error);
    const auto plugin = catalog.get("hello");
    require(plugin && plugin->state == supervisor::CatalogState::Staged,
            "hello not Staged: " + (plugin ? plugin->invalid_reason : "missing"));

    require(runtime.collector.start(), "LogCollector start failed");
    runtime.cache.start();
    manager.setCacheProxy(&runtime.cache);
    manager.startReaper();

    const supervisor::PluginSpec spec{plugin->id, plugin->so_path};
    error.clear();
    require(manager.spawnPlugin(spec, error), "spawn failed: " + error);
    const auto running = pollAny(manager, "Running",
        [](const auto& r) { return state(r) == "Running"; });
    const long gen1 = number(running, "gen");

    // ---- A. 重复/非法生命周期操作 -------------------------------------
    // 同 .so 重复 start 是幂等 no-op（返回 true，不产生新代际）。
    error.clear();
    require(manager.spawnPlugin(spec, error),
            "idempotent same-package start failed: " + error);
    {
        const auto still = record(manager);
        require(state(still) == "Running" && number(still, "gen") == gen1 &&
                number(still, "pid") == number(running, "pid"),
                "duplicate start disturbed the running generation");
    }
    // 不同 .so 的 active 冲突在门禁前即被拒绝。
    error.clear();
    require(!manager.spawnPlugin({"hello", "/tmp/definitely-different.so"}, error),
            "active plugin with different .so must be rejected");
    int port1 = 0; std::string token1;
    require(manager.lookupRunning("hello", &port1, &token1) && port1 > 0 &&
            !token1.empty(), "lookupRunning failed");

    error.clear();
    require(manager.drainPlugin("hello", error), "first drain failed: " + error);
    pollAny(manager, "Stopped", [](const auto& r) {
        return state(r) == "Stopped" && number(r, "pid") <= 0;
    });
    error.clear();
    require(!manager.drainPlugin("hello", error),
            "second drain on Stopped must fail");
    error.clear();
    require(!manager.drainPlugin("ghost", error),
            "drain of unknown plugin must fail");
    error.clear();
    require(!manager.requestReload("hello", "x", "abcdef0123456789", error),
            "reload on stopped plugin must fail");
    error.clear();
    require(!manager.spawnPlugin({"ghost", "/nonexistent/ghost.so"}, error),
            "spawn of unknown package must fail");

    // ---- B. 再启动 → gen+1 → 旧 token 失效 ------------------------------
    error.clear();
    require(manager.spawnPlugin(spec, error), "respawn failed: " + error);
    const auto running2 = pollAny(manager, "Running2",
        [](const auto& r) { return state(r) == "Running"; });
    const long gen2 = number(running2, "gen");
    require(gen2 == gen1 + 1, "restart did not advance gen by exactly 1");
    int port2 = 0; std::string token2;
    require(manager.lookupRunning("hello", &port2, &token2), "lookupRunning gen2");

    // 旧代际 token 直接打沙箱端口：必须 401（K05 gen 参与校验）。
    const std::string stale = rawHttp(port2, token1);
    require(stale.find("401") != std::string::npos ||
            stale.find("invalid or missing X-Sandbox-Token") != std::string::npos,
            "stale-generation token was NOT rejected: " + stale.substr(0, 200));
    // 无 token 也必须 401；新 token 必须 200。
    const std::string noauth = rawHttp(port2, "");
    require(noauth.find("401") != std::string::npos,
            "missing token was NOT rejected: " + noauth.substr(0, 200));
    const std::string fresh = rawHttp(port2, token2);
    require(fresh.find("200") != std::string::npos &&
            fresh.find("Hello from hello plugin") != std::string::npos,
            "fresh token rejected: " + fresh.substr(0, 200));

    // ---- C. 崩溃（SIGKILL）→ 退避自动重启 → gen 再 +1 -------------------
    // 先落一条已完成的 reload receipt，崩溃换代后必须变 Unknown（gen 参与匹配）。
    const std::string old_op = "aaaaaaaabbbbbbbbccccccccdddddddd";
    std::string rerr;
    require(manager.requestReload("hello", "pre-crash", old_op, rerr),
            "pre-crash reload failed: " + rerr);
    {
        const auto deadline = Clock::now() + 10s;
        supervisor::ReloadReceipt rcpt;
        do {
            rcpt = manager.reloadReceipt("hello", old_op);
            if (rcpt.state != supervisor::ReloadState::Pending) break;
            std::this_thread::sleep_for(20ms);
        } while (Clock::now() < deadline);
        require(rcpt.state == supervisor::ReloadState::Succeeded && rcpt.rc == 0,
                "pre-crash reload did not succeed before kill");
    }

    const long crashed_pid = number(record(manager), "pid");
    require(crashed_pid > 0, "no pid to kill");
    require(::kill(static_cast<pid_t>(crashed_pid), SIGKILL) == 0,
            "SIGKILL failed: " + std::string(std::strerror(errno)));

    // reaper waitpid → crashes++ → Backoff(1s) → 自动 respawn
    const auto crashed = pollAny(manager, "crash recorded", [](const auto& r) {
        return number(r, "crashes") >= 1;
    }, 10000);
    require(state(crashed) != "Running", "killed plugin still Running");

    const auto recovered = pollAny(manager, "auto-restart Running",
        [](const auto& r) { return state(r) == "Running"; }, 30000);
    const long gen3 = number(recovered, "gen");
    require(gen3 == gen2 + 1, "crash restart did not advance gen by exactly 1");
    require(number(recovered, "crashes") >= 1, "crash count lost after restart");
    require(manager.reloadReceipt("hello", old_op).state ==
            supervisor::ReloadState::Unknown,
            "pre-crash reload receipt survived generation change");

    // 恢复后业务面仍可用
    const auto resp = ruoyi_sandbox::forwardToPlugin(
        manager, "hello", "GET", "/greet", "", "", "application/json",
        "abnormal-user", "role", "dept", "abnormal-test");
    require(resp.status == 200, "greet after crash-restart failed: " +
            std::to_string(resp.status));

    // ---- D. 最终排空 -----------------------------------------------------
    error.clear();
    require(manager.drainPlugin("hello", error), "final drain failed: " + error);
    pollAny(manager, "final Stopped", [](const auto& r) {
        return state(r) == "Stopped" && number(r, "pid") <= 0;
    });
}

int supervised(const fs::path& root, const std::string& secret) {
    require(::prctl(PR_SET_CHILD_SUBREAPER, 1) == 0, "cannot become cleanup subreaper");
    const pid_t worker = ::fork();
    require(worker >= 0, "cannot fork worker");
    if (worker == 0) {
        if (::setpgid(0, 0) != 0) ::_exit(1);
        int rc = 0;
        try { exercise(root, secret); }
        catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; rc = 1; }
        std::cerr.flush();
        ::_exit(rc);
    }
    if (::setpgid(worker, worker) != 0 && errno != EACCES && errno != ESRCH) {
        ::kill(worker, SIGKILL);
        while (::waitpid(worker, nullptr, 0) < 0 && errno == EINTR) {}
        throw std::runtime_error("cannot isolate worker process group");
    }
    const auto deadline = Clock::now() + 90s;
    int status = 0;
    bool timed_out = false;
    for (;;) {
        const pid_t result = ::waitpid(worker, &status, WNOHANG);
        if (result == worker) break;
        if (result < 0 && errno != EINTR) {
            ::kill(-worker, SIGKILL);
            throw std::runtime_error("waitpid worker failed");
        }
        if (Clock::now() >= deadline) { timed_out = true; break; }
        std::this_thread::sleep_for(20ms);
    }
    ::kill(-worker, SIGKILL);
    if (timed_out) {
        while (::waitpid(worker, &status, 0) < 0 && errno == EINTR) {}
        std::cerr << "FAIL: abnormal test exceeded 90s deadline\n";
    }
    const auto cleanup_deadline = Clock::now() + 2s;
    for (;;) {
        const pid_t pid = ::waitpid(-1, nullptr, WNOHANG);
        if (pid > 0 || (pid < 0 && errno == EINTR)) continue;
        if (pid < 0 && errno == ECHILD) break;
        if (Clock::now() >= cleanup_deadline) {
            std::cerr << "FAIL: child cleanup exceeded 2s deadline\n";
            return 1;
        }
        std::this_thread::sleep_for(10ms);
    }
    return !timed_out && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "__sandbox") == 0) return ruoyi_sandbox::runSandbox();
    if (::geteuid() != 0) {
        std::cerr << "SKIP: root is required for namespaces/setuid isolation (return 77)\n";
        return 77;
    }
    try {
        require(argc == 2, "usage: sandbox_abnormal_test /absolute/path/to/hello.so");
        const fs::path source(argv[1]);
        require(source.is_absolute() && fs::is_regular_file(source),
                "argv[1] must name an existing absolute-path built hello.so");
        TempTree temp;
        const auto root = temp.path();
        fs::permissions(root, fs::perms::owner_all | fs::perms::group_read |
                       fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec);
        const auto package = root / "plugins" / "hello";
        fs::create_directories(package);
        fs::create_directories(root / "data");
        fs::create_directories(root / "logs");
        const auto directory_mode = fs::perms::owner_all | fs::perms::group_read |
                                    fs::perms::group_exec | fs::perms::others_read |
                                    fs::perms::others_exec;
        for (const auto& dir : {root / "plugins", package, root / "data", root / "logs"})
            fs::permissions(dir, directory_mode);
        fs::copy_file(source, package / "hello.so");
        fs::permissions(package / "hello.so", fs::perms::owner_read | fs::perms::owner_write |
                        fs::perms::group_read | fs::perms::others_read);
        const std::string secret = "sandbox-abnormal-only-signing-secret";
        const auto manifest = signed_fixture::withIntegrity(makeManifest(), package, "hello.so");
        writeFile(package / "manifest.json", manifest);
        writeFile(package / "manifest.sig",
                  rycrypto::hexEncode(rycrypto::hmacSha256(secret, manifest)) + "\n");
        for (const auto& name : {"manifest.json", "manifest.sig"})
            fs::permissions(package / name, fs::perms::owner_read | fs::perms::owner_write |
                            fs::perms::group_read | fs::perms::others_read);
        const int rc = supervised(root, secret);
        if (rc != 0) {
            std::cerr << "Sandbox log (before deleting owned temp tree):\n";
            std::ifstream log(root / "logs" / "plugin.hello.jsonl", std::ios::binary);
            if (log) std::cerr << log.rdbuf();
        }
        return rc;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
