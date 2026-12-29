// Linux-only, Drogon-free integration driver. Link the ruoyi_sandbox static target.
// argv[1] must be an absolute path to the already-built ruoyi_hello_plugin .so.
// No compilation, shell command, account creation or isolation bypass occurs here.
#include "../ruoyi_sandbox.h"
#include "../common/hmac.h"
#include "signed_fixture.h"
#include "../common/json.h"
#include "../supervisor/cache_proxy.h"
#include "../supervisor/install_gate.h"
#include "../supervisor/plugin_catalog.h"

#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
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
#include <iterator>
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

// Only this mkdtemp-created tree is ever removed. In particular argv[1] is read-only.
class TempTree {
public:
    TempTree() {
        char pattern[] = "/tmp/ruoyi-sandbox-integration-XXXXXX";
        char* p = ::mkdtemp(pattern);
        require(p != nullptr, "mkdtemp failed: " + std::string(std::strerror(errno)));
        path_ = p;
    }
    ~TempTree() {
        std::error_code ec;
        fs::remove_all(path_, ec); // remove_all does not follow directory symlinks
        if (ec) std::cerr << "cleanup failed for " << path_ << ": " << ec.message() << '\n';
    }
    const fs::path& path() const { return path_; }
    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;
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
    require(ryjson::parse(raw, status) && status.isArray(), "invalid manager status: " + raw);
    for (const auto& item : status.arr) {
        const auto* id = item.find("id");
        if (id && id->getString() == "hello") return item;
    }
    throw std::runtime_error("hello missing from manager status: " + raw);
}

long number(const ryjson::Value& value, const char* key) {
    const auto* field = value.find(key);
    require(field && field->isNumber(), std::string("missing numeric status field: ") + key);
    return field->getInt();
}

std::string state(const ryjson::Value& value) {
    const auto* field = value.find("state");
    require(field && field->isString(), "missing state");
    return field->getString();
}

template<class Predicate>
ryjson::Value poll(supervisor::SandboxManager& manager, const char* what, Predicate done) {
    const auto deadline = Clock::now() + 10s;
    do {
        auto current = record(manager);
        const auto current_state = state(current);
        require(current_state != "Failed" && current_state != "Backoff",
                std::string(what) + ": unexpected lifecycle failure: " + manager.statusJson());
        if (done(current)) return current;
        std::this_thread::sleep_for(25ms);
    } while (Clock::now() < deadline);
    throw std::runtime_error(std::string("timeout waiting for ") + what + ": " + manager.statusJson());
}

// Declaration order keeps collector/cache alive until manager destruction completes.
struct Runtime {
    supervisor::LogCollector collector;
    supervisor::CacheProxy cache;
    supervisor::SandboxManager manager;
    Runtime(const std::string& secret, const fs::path& root)
        : collector((root / "logs").string()),
          manager(secret, (root / "data").string(), collector) {}
    ~Runtime() {
        // Reaper remains active during shutdown so children can actually be reaped.
        manager.shutdownAll();
        manager.stopReaper();
        // shutdownAll sends SIGKILL without waitpid; finish collecting our children.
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

void greet(supervisor::SandboxManager& manager) {
    const auto response = ruoyi_sandbox::forwardToPlugin(
        manager, "hello", "GET", "/greet", "", "", "application/json",
        "integration-user", "integration-role", "integration-dept", "sandbox-integration");
    ryjson::Value body;
    require(response.status == 200, "GET /greet status=" + std::to_string(response.status) +
            " body=" + response.body);
    require(ryjson::parse(response.body, body), "GET /greet returned invalid JSON");
    const auto* msg = body.find("msg");
    const auto* abi = body.find("abi_version");
    require(msg && msg->getString() == "Hello from hello plugin (sandboxed)" &&
            abi && abi->getInt() == 1, "unexpected /greet response: " + response.body);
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
    require(plugin->version == "1.0.0" && catalog.findRoute("hello", "GET", "/greet").has_value(),
            "catalog metadata/route mismatch");
    require(manager.statusJson() == "[]" && !manager.lookupRunning("hello", nullptr, nullptr),
            "directory discovery unexpectedly started a plugin");

    require(runtime.collector.start(), "LogCollector start failed");
    runtime.cache.start();
    manager.setCacheProxy(&runtime.cache);
    manager.startReaper();
    require(manager.statusJson() == "[]", "manager/cache startup unexpectedly spawned a plugin");
    const supervisor::PluginSpec spec{plugin->id, plugin->so_path};
    error.clear();
    const bool spawned = manager.spawnPlugin(spec, error);
    require(spawned, "spawn failed (NOT a skip): " + error + "; status=" + manager.statusJson());
    const auto running = poll(manager, "Running", [](const auto& r) { return state(r) == "Running"; });
    const long generation = number(running, "gen");
    require(number(running, "pid") > 0 && number(running, "port") > 0, "invalid Running pid/port");
    require(number(running, "actual_tier") == 4 || number(running, "actual_tier") == 2,
            "Running published without verified isolation tier");
    const auto* isolation_report = running.find("actual_isolation");
    require(isolation_report && isolation_report->isObject(), "missing actual isolation bootstrap report");
    greet(manager);
    const auto active_before_update = manager.statusJson();
    require(!manager.stagePackage(spec, "update", error), "running update accepted");
    require(manager.statusJson() == active_before_update, "running update mutated runtime");

    const std::string reload_id = "0123456789abcdef0123456789abcdef";
    require(!manager.requestReload("hello", "bad\nreason", reload_id, error),
            "reload command injection accepted");
    require(manager.requestReload("hello", "sandbox-integration", reload_id, error),
            "requestReload failed: " + error);
    const auto receipt_deadline = Clock::now() + 10s;
    supervisor::ReloadReceipt receipt;
    do {
        receipt = manager.reloadReceipt("hello", reload_id);
        if (receipt.state != supervisor::ReloadState::Pending) break;
        std::this_thread::sleep_for(20ms);
    } while (Clock::now() < receipt_deadline);
    require(receipt.state == supervisor::ReloadState::Succeeded && receipt.rc == 0 &&
            receipt.gen == generation, "reload missing successful correlated receipt");
    require(!manager.requestReload("hello", "duplicate", reload_id, error),
            "duplicate reload operation id accepted");
    const auto reloaded = record(manager);
    require(state(reloaded) == "Running" && number(reloaded, "gen") == generation,
            "reload changed state/generation");
    greet(manager);

    error.clear();
#ifdef RUOYI_TEST_HANGING_STOP
    const auto stop_started = Clock::now();
    require(!manager.drainPlugin("hello", error), "hanging stop falsely succeeded");
    const auto duration = Clock::now() - stop_started;
    require(duration >= 2500ms && duration < 6s, "host stop deadline outside expected bound");
    const auto failed = record(manager);
    require(state(failed) == "Failed" && number(failed, "pid") <= 0,
            "hanging stop not failed/reaped");
    require(!manager.lookupRunning("hello", nullptr, nullptr), "failed stop remained dispatchable");
    return;
#endif
    const bool draining = manager.drainPlugin("hello", error);
    require(draining, "drain failed: " + error);
    require(!manager.lookupRunning("hello", nullptr, nullptr), "draining plugin still dispatchable");
    const auto stopped = poll(manager, "Stopped", [](const auto& r) {
        return state(r) == "Stopped" && number(r, "pid") <= 0;
    });
    require(number(stopped, "gen") == generation && number(stopped, "crashes") == 0,
            "graceful stop altered generation/crash count");

    // Same bytes, signature, path and version: explicit restart, not reset/reinstall.
    error.clear();
    const bool restarted = manager.spawnPlugin(spec, error);
    require(restarted, "same-version restart failed: " + error);
    const auto again = poll(manager, "restarted Running", [](const auto& r) { return state(r) == "Running"; });
    require(number(again, "gen") == generation + 1, "restart did not advance generation exactly once");
    require(manager.reloadReceipt("hello", reload_id).state == supervisor::ReloadState::Unknown,
            "old generation reload receipt remained valid after restart");
    greet(manager);
    error.clear();
    const bool final_drain = manager.drainPlugin("hello", error);
    require(final_drain, "final drain failed: " + error);
    const auto final = poll(manager, "final Stopped", [](const auto& r) {
        return state(r) == "Stopped" && number(r, "pid") <= 0;
    });
    require(number(final, "crashes") == 0 && number(final, "inflight") == 0,
            "final stop left crashes/inflight requests");

    // Stage-three acceptance: exercise the exact catalog->manager commit used by
    // the HTTP worker, while retaining the real subprocess/isolation path.
    const fs::path package_dir = root / "plugins/hello";
    const fs::path marker = root / "data/hello/preserved.txt";
    writeFile(marker, "stage-three-data-must-survive");
    auto check_data = [&] {
        std::ifstream in(marker, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        require(text == "stage-three-data-must-survive", "update/reinstall changed business data");
    };
    auto deploy_manifest = [&](const std::string& unsigned_raw, bool valid_signature) {
        // Recompute integrity after metadata edits, then sign the exact result.
        const auto raw = signed_fixture::withIntegrity(unsigned_raw, package_dir, "hello.so");
        // Keep temporary publication files outside the allowlisted package.
        const auto next_manifest = root / "manifest.json.next";
        const auto next_signature = root / "manifest.sig.next";
        writeFile(next_manifest, raw);
        writeFile(next_signature, valid_signature
            ? rycrypto::hexEncode(rycrypto::hmacSha256(secret, raw)) + "\n" : "invalid-signature\n");
        fs::permissions(next_manifest, fs::perms::owner_read |
            fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read);
        fs::permissions(next_signature, fs::perms::owner_read |
            fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read);
        fs::rename(next_manifest, package_dir / "manifest.json");
        fs::rename(next_signature, package_dir / "manifest.sig");
    };
    std::string version_two = makeManifest();
    const auto version_pos = version_two.find("1.0.0");
    require(version_pos != std::string::npos, "fixture version missing");
    version_two.replace(version_pos, 5, "1.1.0");
    const auto catalog_before_bad = catalog.snapshot();
    const auto runtime_before_bad = manager.statusJson();
    deploy_manifest(version_two, false);
    supervisor::PreparedPlugin invalid;
    require(!catalog.prepare("hello", invalid, error), "bad-signature update accepted");
    require(catalog.snapshot() == catalog_before_bad && manager.statusJson() == runtime_before_bad,
            "bad-signature update changed published state");
    check_data();

    deploy_manifest(version_two, true);
    auto commit = [&](const std::string& mode) {
        supervisor::PreparedPlugin candidate;
        require(catalog.prepare("hello", candidate, error), "prepare failed: " + error);
        const bool published = catalog.publish(candidate,
            [&](const supervisor::CatalogPlugin& p, std::string& stage_error) {
                return manager.stagePackage({p.id, p.so_path}, mode, stage_error);
            }, error);
        require(published, mode + " commit failed: " + error);
        require(state(record(manager)) == "Staged" &&
                !manager.lookupRunning("hello", nullptr, nullptr), mode + " unexpectedly started plugin");
        check_data();
    };
    commit("update");
    require(catalog.get("hello")->version == "1.1.0", "updated version not published");
    require(number(record(manager), "gen") == generation + 1, "update advanced generation before start");
    require(manager.spawnPlugin(spec, error), "updated package start failed: " + error);
    require(number(record(manager), "gen") == generation + 2, "updated start generation incorrect");
    greet(manager);
    require(manager.drainPlugin("hello", error), "updated package drain failed: " + error);
    poll(manager, "updated Stopped", [](const auto& r) {
        return state(r) == "Stopped" && number(r, "pid") <= 0;
    });
    require(manager.uninstallPlugin("hello", error), "uninstall failed: " + error);
    const auto removed = record(manager);
    require(removed.find("visible") && !removed.find("visible")->getBool(true), "uninstall remained visible");
    require(!manager.spawnPlugin(spec, error), "uninstalled plugin started without reinstall");
    check_data();
    commit("reinstall");
    require(manager.spawnPlugin(spec, error), "reinstalled package start failed: " + error);
    require(number(record(manager), "gen") == generation + 3, "reinstall reused generation");
    greet(manager);
    require(manager.drainPlugin("hello", error), "reinstalled drain failed: " + error);
    poll(manager, "reinstalled Stopped", [](const auto& r) {
        return state(r) == "Stopped" && number(r, "pid") <= 0;
    });
    check_data();
    std::cout << "PASS: stopped manifest-version update, reinstall, rejection and data retention\n";
}

// A separate pre-thread worker makes the 60s deadline cover blocking library calls
// as well as polling and destructors. The parent owns the temp tree throughout.
int supervised(const fs::path& root, const std::string& secret) {
    require(::prctl(PR_SET_CHILD_SUBREAPER, 1) == 0, "cannot become cleanup subreaper");
    const pid_t worker = ::fork();
    require(worker >= 0, "cannot fork integration worker");
    if (worker == 0) {
        if (::setpgid(0, 0) != 0) ::_exit(1);
        int rc = 0;
        try { exercise(root, secret); }
        catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; rc = 1; }
        std::cerr.flush();
        ::_exit(rc); // exercise has already unwound its RAII resources
    }
    // Also set it here to close the race before a timeout signal.
    if (::setpgid(worker, worker) != 0 && errno != EACCES && errno != ESRCH) {
        ::kill(worker, SIGKILL);
        while (::waitpid(worker, nullptr, 0) < 0 && errno == EINTR) {}
        throw std::runtime_error("cannot isolate integration worker process group");
    }
    const auto deadline = Clock::now() + 60s;
    int status = 0;
    bool timed_out = false;
    for (;;) {
        const pid_t result = ::waitpid(worker, &status, WNOHANG);
        if (result == worker) break;
        if (result < 0 && errno != EINTR) {
            ::kill(-worker, SIGKILL);
            throw std::runtime_error("waitpid integration worker failed");
        }
        if (Clock::now() >= deadline) { timed_out = true; break; }
        std::this_thread::sleep_for(20ms);
    }
    // Kill only this test's process group, including any leaked gen1; killing gen1
    // also tears down its PID namespace. Never signal unrelated system processes.
    ::kill(-worker, SIGKILL);
    if (timed_out) {
        while (::waitpid(worker, &status, 0) < 0 && errno == EINTR) {}
        std::cerr << "FAIL: integration exceeded total 60s deadline\n";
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
        require(argc == 2, "usage: sandbox_integration_test /absolute/path/to/hello.so");
        const fs::path source(argv[1]);
        require(source.is_absolute() && fs::is_regular_file(source),
                "argv[1] must name an existing absolute-path built hello.so");
        TempTree temp;
        const auto root = temp.path();
        // mkdtemp is 0700; allow the sandbox's dropped uid to traverse/read only.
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
        const std::string secret = "sandbox-integration-only-signing-secret";
        const auto manifest = signed_fixture::withIntegrity(makeManifest(), package, "hello.so");
        writeFile(package / "manifest.json", manifest);
        // G1 is lowercase hex HMAC-SHA256(secret, exact manifest raw bytes).
        writeFile(package / "manifest.sig",
                  rycrypto::hexEncode(rycrypto::hmacSha256(secret, manifest)) + "\n");
        for (const auto& name : {"manifest.json", "manifest.sig"})
            fs::permissions(package / name, fs::perms::owner_read | fs::perms::owner_write |
                            fs::perms::group_read | fs::perms::others_read);
        std::string error;
        std::vector<std::string> warnings;
        const auto gate = supervisor::checkInstallPackage(
            (package / "hello.so").string(), secret, {}, error, &warnings);
        require(gate == supervisor::GateResult::kPass && warnings.empty(),
                "generated package did not pass non-legacy install gate: " + error);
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
