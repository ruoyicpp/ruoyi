// Linux-only, Drogon-free; link the existing ruoyi_sandbox static target manually.
// Self-contained main; no root, sandbox process, dlopen or build-system change.
#include "../supervisor/sandbox_manager.h"
#include "../supervisor/log_collector.h"
#include "../common/hmac.h"
#include "signed_fixture.h"
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <tuple>
#include <chrono>
#include <filesystem>

namespace supervisor {
struct PackageStageTestAccess {
    static std::vector<SandboxRec>& records(SandboxManager& m) { return m.recs_; }
};
}
namespace {
using namespace supervisor;
void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
// Every record field is checked, including receipts, to catch partial mutation.
bool same(const SandboxRec& a, const SandboxRec& b) {
    auto fields = [](const SandboxRec& r) {
        return std::tie(r.id, r.so, r.gen, r.pid, r.port, r.token, r.state,
            r.crashes, r.restart_at_ms, r.shutting_down, r.visible, r.inflight,
            r.ctl_fd, r.env_buf, r.db_pool_size, r.max_body_mb, r.db_qps,
            r.resources_json, r.last_ops_report, r.ops_restart, r.rss_stage,
            r.cgroup_gen, r.mem_limit_mb, r.prev_cpu_jiffies, r.prev_cpu_ms,
            r.so_sha, r.manifest_sha);
    };
    if (fields(a) != fields(b) || a.reload_receipts.size() != b.reload_receipts.size())
        return false;
    for (size_t i = 0; i < a.reload_receipts.size(); ++i) {
        const auto& x = a.reload_receipts[i]; const auto& y = b.reload_receipts[i];
        if (std::tie(x.state, x.operation_id, x.gen, x.rc, x.report) !=
            std::tie(y.state, y.operation_id, y.gen, y.rc, y.report)) return false;
    }
    return true;
}
struct Fixture {
    std::string dir;
    LogCollector collector{"/tmp"};
    SandboxManager manager;
    Fixture() : dir(tempDir()), manager("stage-secret", dir, collector) {
        std::filesystem::create_directory(dir + "/package");
    }
    static std::string tempDir() {
        char path[] = "/tmp/package-stage-XXXXXX";
        char* p = ::mkdtemp(path);
        require(p != nullptr, "mkdtemp"); return p;
    }
    ~Fixture() {
        // Sentinel PIDs must never reach shutdownAll/kill. No reaper is started.
        for (auto& r : records()) {
            r.pid = -1;
            if (r.ctl_fd >= 0) ::close(r.ctl_fd);
            r.ctl_fd = -1;
        }
        records().clear();
        std::error_code ignored;
        std::filesystem::remove_all(dir, ignored);
    }
    std::vector<SandboxRec>& records() { return PackageStageTestAccess::records(manager); }
    PluginSpec spec() const { return {"stage_test", dir + "/package/plugin.so"}; }
    void write(const char* name, const std::string& bytes) {
        // Business data belongs to the host data tree, never the signed package.
        const auto path = dir + (std::string(name) == "data-marker" ? "/" : "/package/") + name;
        FILE* f = std::fopen(path.c_str(), "wb");
        require(f != nullptr, "create fixture file");
        bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
        if (std::fclose(f) != 0) ok = false;
        require(ok, "write fixture file");
    }
    void package(const std::string& id = "stage_test", int memory = 128) {
        // Deliberately not an ELF: staging must never load or execute .so bytes.
        write("plugin.so", "package bytes, not executable");
        std::string raw = "{\"id\":\"" + id + "\",\"abi_version\":\"1\","
            "\"sdk_version\":\"1.2\",\"schema_version\":\"0\","
            "\"resources\":{\"memory_mb\":" + std::to_string(memory) +
            ",\"cpu_seconds\":10,\"db_pool_size\":2,\"max_body_mb\":13,\"qps\":9}}";
        raw = signed_fixture::withIntegrity(raw, dir + "/package", "plugin.so");
        write("manifest.json", raw);
        write("manifest.sig", rycrypto::hexEncode(rycrypto::hmacSha256("stage-secret", raw)));
    }
    void seed(SbState state = SbState::Stopped, bool visible = true) {
        SandboxRec r;
        r.id = "stage_test"; r.so = "old.so"; r.gen = 23; r.port = 777;
        r.token = "old-token"; r.state = state; r.visible = visible;
        r.crashes = 4; r.restart_at_ms = 999; r.shutting_down = true;
        r.env_buf = "old-envelope"; r.db_pool_size = 0; r.max_body_mb = 4;
        r.db_qps = 3; r.resources_json = "old-resources";
        r.last_ops_report = "old-report"; r.ops_restart = true;
        r.rss_stage = 2; r.cgroup_gen = 23; r.mem_limit_mb = 64;
        r.prev_cpu_jiffies = 100; r.prev_cpu_ms = 200;
        r.so_sha = "old-so-sha"; r.manifest_sha = "old-manifest-sha";
        ReloadReceipt receipt;
        receipt.state = ReloadState::Pending; receipt.operation_id = "ab";
        receipt.gen = 23; receipt.rc = 5; receipt.report = "old-receipt";
        r.reload_receipts.push_back(receipt);
        records().push_back(std::move(r));
    }
    void rejected(const std::string& mode, const std::string& message) {
        auto before = records();
        std::string err;
        require(!manager.stagePackage(spec(), mode, err), "expected stage rejection");
        require(!err.empty() && err.find(message) != std::string::npos, "rejection reason");
        require(records().size() == before.size(), "rejection changed record count");
        for (size_t i = 0; i < before.size(); ++i)
            require(same(records()[i], before[i]), "rejection mutated original record");
    }
};
}
int main() {
    try {
        // Empty/staging-only managers must not pay the child shutdown grace period.
        const auto began = std::chrono::steady_clock::now();
        {
            Fixture f;
            for (int i = 0; i < 3; ++i) f.manager.shutdownAll();
        }
        require(std::chrono::steady_clock::now() - began < std::chrono::seconds(2),
                "empty manager shutdown unnecessarily waits for children");
        // A valid signed package ensures these failures are lifecycle decisions.
        for (auto state : {SbState::Absent, SbState::Staged, SbState::Starting,
                           SbState::Running, SbState::Draining, SbState::Stopped,
                           SbState::Backoff, SbState::Failed}) {
            for (bool visible : {false, true}) {
                for (const char* mode : {"install", "update", "reinstall"}) {
                    bool eligible = std::string(mode) == "update" ? visible &&
                        (state == SbState::Stopped || state == SbState::Staged) :
                        std::string(mode) == "reinstall" && !visible && state == SbState::Stopped;
                    if (eligible) continue;
                    Fixture f; f.package(); f.seed(state, visible); f.rejected(mode, "");
                }
            }
        }
        for (const char* mode : {"update", "reinstall", "", "INSTALL", "unknown"}) {
            Fixture f; f.package(); f.rejected(mode, "");
        }
        for (const char* mode : {"update", "reinstall"}) {
            for (int lease : {0, 1, -1}) {
                Fixture f; f.package(); f.seed(SbState::Stopped, std::string(mode) == "update");
                if (lease == 0) f.records()[0].pid = 2147483647;
                else f.records()[0].inflight = lease;
                f.rejected(mode, "process or request leases");
            }
        }
        for (const char* mode : {"install", "update", "reinstall"}) {
            // All gate/read failures must preserve the complete old record.
            for (int failure = 0; failure < 6; ++failure) {
                Fixture f;
                if (std::string(mode) != "install")
                    f.seed(SbState::Stopped, std::string(mode) == "update");
                if (failure != 0) f.package();
                const char* expected = "install gate rejected";
                if (failure == 1) f.write("manifest.sig", "bad signature");
                if (failure == 2) f.package("other_id");
                if (failure == 2) expected = "id mismatch";
                if (failure == 3) f.package("stage_test", 513);
                if (failure == 4) ::unlink(f.spec().so.c_str()); // missing artifact fails at install gate
                if (failure == 5) f.write("manifest.json", "not json");
                f.rejected(mode, expected);
            }
        }
        // Successful install/update/reinstall and repeat Staged updates.
        for (const char* mode : {"install", "update", "reinstall"}) {
            Fixture f; f.package(); f.write("data-marker", "preserve data");
            int peer = -1;
            if (std::string(mode) != "install") {
                f.seed(SbState::Stopped, std::string(mode) == "update");
                int sv[2]; require(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
                f.records()[0].ctl_fd = sv[0]; peer = sv[1];
            }
            std::string err = "stale error";
            require(f.manager.stagePackage(f.spec(), mode, err), "successful staging");
            const auto& r = f.records()[0];
            SandboxRec expected;
            expected.id = f.spec().id; expected.so = f.spec().so;
            expected.gen = std::string(mode) == "install" ? 0 : 23;
            expected.state = SbState::Staged;
            expected.db_pool_size = 2; expected.max_body_mb = 13;
            expected.db_qps = 9; expected.mem_limit_mb = 128;
            expected.resources_json = r.resources_json;
            expected.so_sha = r.so_sha; expected.manifest_sha = r.manifest_sha;
            require(err.empty() && same(r, expected), "staged metadata and runtime reset");
            require(!r.resources_json.empty() && !r.so_sha.empty() && !r.manifest_sha.empty(), "fresh metadata");
            if (peer >= 0) { char c; require(::recv(peer, &c, 1, MSG_DONTWAIT) == 0, "old control fd closed"); ::close(peer); }
            require(::access((f.dir + "/data-marker").c_str(), F_OK) == 0, "data retained");
            SandboxRec before = r;
            require(f.manager.stagePackage(f.spec(), "update", err), "same bytes update allowed");
            require(same(before, f.records()[0]), "same bytes preserve generation and metadata");
            f.package("stage_test", 256);
            require(f.manager.stagePackage(f.spec(), "update", err), "changed manifest update");
            require(f.records()[0].gen == before.gen && f.records()[0].mem_limit_mb == 256 &&
                    f.records()[0].manifest_sha != before.manifest_sha, "updated resources and fingerprint");
        }
        std::puts("package_stage_test: PASS");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "package_stage_test: FAIL: %s\n", e.what());
        return 1;
    }
}
