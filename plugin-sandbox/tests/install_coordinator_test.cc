#include "../database/install_coordinator.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace plugindb {
struct InstallCoordinatorTestAccess {
    static void fault(InstallCoordinator& c, std::function<bool(const std::string&)> f) {
        c.before_save_ = std::move(f);
    }
};
} // namespace plugindb

namespace {
using plugindb::Hooks;
using plugindb::InstallCoordinator;
using plugindb::InstallCoordinatorTestAccess;
const std::string kDigest(64, 'a');
const std::string kOther(64, 'b');
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct Directory {
    std::string path;
    Directory() {
        // /tmp is deliberately not resolved with realpath: the implementation
        // must reject a symlink ancestor instead of silently following it.
        char pattern[] = "/tmp/install-coordinator-test-XXXXXX";
        char* p = ::mkdtemp(pattern);
        check(p != nullptr, "mkdtemp"); path = p;
        check(::chmod(path.c_str(), 0700) == 0, "chmod directory");
    }
    ~Directory() {
        for (const auto& name : {"demo.json", "other.json", ".install.lock", "alias", "hard", "fifo"})
            ::unlink((path + "/" + name).c_str());
        ::rmdir(path.c_str());
    }
};
Hooks counters(int& initialize, int& publish) {
    return Hooks{[&](std::string&) { ++initialize; return true; },
                 [&](std::string&) { ++publish; return true; }};
}
std::string contents(const std::string& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void writeRecord(const Directory& d, const std::string& text) {
    const std::string path = d.path + "/demo.json";
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    check(fd >= 0, "create fixture");
    std::size_t offset = 0;
    while (offset < text.size()) {
        ssize_t n = ::write(fd, text.data() + offset, text.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        check(n > 0, "write fixture"); offset += static_cast<std::size_t>(n);
    }
    check(::close(fd) == 0, "close fixture");
}
std::string fixture(const std::string& phase, const std::string& error = "") {
    return "{\"id\":\"demo\",\"digest\":\"" + kDigest +
           "\",\"op\":\"old\",\"phase\":\"" + phase + "\",\"error\":\"" + error + "\"}";
}
void expectChild(pid_t pid, int code) {
    check(pid > 0, "fork");
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) check(errno == EINTR, "waitpid");
    check(WIFEXITED(status) && WEXITSTATUS(status) == code, "child result");
}
void normalAndRestart() {
    Directory d;
    std::string error;
    InstallCoordinator c(d.path);
    check(!c.read("demo", error) && error.empty(), "missing status");
    int init = 0, pub = 0;
    std::vector<std::string> saved;
    InstallCoordinatorTestAccess::fault(c, [&](const std::string& p) { saved.push_back(p); return true; });
    check(c.run("demo", kDigest, "op1", counters(init, pub), error), "normal run");
    check(error.empty() && init == 1 && pub == 1, "normal hooks");
    check(saved == std::vector<std::string>({"prepared", "initializing", "database_ready", "publishing", "completed"}), "phase order");
    auto record = c.read("demo", error);
    check(record && record->phase == "completed" && record->op == "op1", "status completed");
    struct stat st{};
    check(::lstat((d.path + "/demo.json").c_str(), &st) == 0 && (st.st_mode & 07777) == 0600 && st.st_nlink == 1, "journal permissions");
    // Reconstruct both coordinator and volatile state. Completed is not a cache hit.
    InstallCoordinator restarted(d.path);
    bool memoryPublished = false;
    Hooks hooks{[&](std::string&) { ++init; return true; },
                [&](std::string&) { ++pub; memoryPublished = true; return true; }};
    check(restarted.run("demo", kDigest, "op2", hooks, error), "restart replay");
    check(init == 2 && pub == 2 && memoryPublished, "restore publication");
    check(restarted.run("demo", kOther, "op3", hooks, error), "completed accepts new digest");
}
void failuresAndRetry() {
    for (const std::string failed : {"initializing", "publishing"}) {
        Directory d;
        InstallCoordinator c(d.path);
        std::string error;
        int init = 0, pub = 0;
        Hooks hooks{[&](std::string& e) { ++init; e = "password=TOP_SECRET"; return failed != "initializing"; },
                    [&](std::string& e) { ++pub; e = "token=TOP_SECRET"; return false; }};
        check(!c.run("demo", kDigest, "op", hooks, error), "callback failure");
        check(error == failed + "_failed", "sanitized callback error");
        auto r = c.read("demo", error);
        check(r && r->phase == "needs_review" && r->error == failed + "_failed", "review callback");
        check(contents(d.path + "/demo.json").find("TOP_SECRET") == std::string::npos, "no sensitive callback content");
        check(!c.run("demo", kOther, "different", counters(init, pub), error), "block unfinished digest");
        check(error == "unfinished_digest_conflict", "conflict error");
        const int previousInit = init, previousPub = pub;
        InstallCoordinator restarted(d.path);
        check(restarted.run("demo", kDigest, "retry", counters(init, pub), error), "same digest retry");
        check(init == previousInit + 1 && pub == previousPub + 1, "retry both hooks");
    }
    Directory d;
    InstallCoordinator c(d.path);
    std::string error;
    Hooks throwing{[](std::string&) -> bool { throw std::runtime_error("SECRET"); }, [](std::string&) { return true; }};
    check(!c.run("demo", kDigest, "op", throwing, error) && error == "initializing_failed", "exception sanitized");
}
void saveFailures() {
    for (const std::string failed : {"prepared", "initializing", "database_ready", "publishing", "completed"}) {
        Directory d;
        InstallCoordinator c(d.path);
        std::string error;
        int init = 0, pub = 0;
        InstallCoordinatorTestAccess::fault(c, [&](const std::string& p) { return p != failed; });
        check(!c.run("demo", kDigest, "op", counters(init, pub), error), "save failure");
        check(error == failed + "_save_failed", "save error phase");
        check(init == ((failed == "database_ready" || failed == "publishing" || failed == "completed") ? 1 : 0), "save init ordering");
        check(pub == (failed == "completed" ? 1 : 0), "save publish ordering");
        auto r = c.read("demo", error);
        check(r && r->phase == "needs_review" && r->error == failed + "_save_failed", "save failure reviewed");
        InstallCoordinator restarted(d.path);
        check(!restarted.run("demo", kOther, "new", counters(init, pub), error), "failed save blocks different digest");
        check(restarted.run("demo", kDigest, "retry", counters(init, pub), error), "failed save retry");
    }
    // Failure of the needs_review save must preserve the last durable phase.
    Directory d;
    InstallCoordinator c(d.path);
    std::string error;
    int init = 0, pub = 0;
    InstallCoordinatorTestAccess::fault(c, [](const std::string& p) { return p != "publishing" && p != "needs_review"; });
    check(!c.run("demo", kDigest, "op", counters(init, pub), error), "review save failure");
    auto r = c.read("demo", error);
    check(r && r->phase == "database_ready", "retain durable phase");
    InstallCoordinator restarted(d.path);
    check(restarted.run("demo", kDigest, "retry", counters(init, pub), error), "durable phase retry");
    check(init == 2 && pub == 1, "revalidate after review save failure");
}
void crashRecovery() {
    for (const std::string durable : {"prepared", "initializing", "database_ready", "publishing", "completed"}) {
        Directory d;
        const pid_t pid = ::fork();
        if (pid == 0) {
            InstallCoordinator c(d.path);
            bool previousSaved = false;
            InstallCoordinatorTestAccess::fault(c, [&](const std::string& p) {
                if (previousSaved) ::_exit(73);
                previousSaved = p == durable;
                return true;
            });
            int init = 0, pub = 0;
            std::string error;
            if (!c.run("demo", kDigest, "old", counters(init, pub), error)) ::_exit(74);
            ::_exit(73); // completed was the final durable write
        }
        expectChild(pid, 73);
        InstallCoordinator restarted(d.path);
        std::string error;
        auto r = restarted.read("demo", error);
        check(r && r->phase == durable, "crash durable phase");
        int init = 0, pub = 0;
        if (durable != "completed")
            check(!restarted.run("demo", kOther, "new", counters(init, pub), error), "interrupted digest conflict");
        check(restarted.run("demo", kDigest, "retry", counters(init, pub), error), "restart crash replay");
        check(init == 1 && pub == 1, "all durable phases rerun hooks");
    }
    // Crash inside publish after an external side effect: still rerun init + publish.
    Directory d;
    const pid_t pid = ::fork();
    if (pid == 0) {
        InstallCoordinator c(d.path);
        std::string e;
        Hooks h{[](std::string&) { return true; }, [](std::string&) -> bool { ::_exit(75); }};
        c.run("demo", kDigest, "old", h, e); ::_exit(76);
    }
    expectChild(pid, 75);
    InstallCoordinator c(d.path);
    int init = 0, pub = 0;
    std::string error;
    check(c.run("demo", kDigest, "retry", counters(init, pub), error) && init == 1 && pub == 1, "publishing interruption replay");
}
void locking() {
    Directory d;
    InstallCoordinator c(d.path);
    std::string error;
    Hooks h{[&](std::string&) {
        InstallCoordinator nested(d.path);
        int i = 0, p = 0;
        std::string e;
        check(!nested.run("other", kDigest, "nested", counters(i, p), e) && e == "state_lock_failed", "nonreentrant run");
        check(!nested.read("demo", e) && e == "state_lock_failed", "nonreentrant read");
        const pid_t pid = ::fork();
        if (pid == 0) {
            // inherited outer lock remains held; another open must conflict.
            InstallCoordinator child(d.path);
            const bool ok = child.run("other", kDigest, "child", counters(i, p), e);
            ::_exit(!ok && e == "state_lock_failed" ? 77 : 78);
        }
        expectChild(pid, 77);
        return true;
    }, [](std::string&) { return true; }};
    check(c.run("demo", kDigest, "outer", h, error), "outer lock run");
}
void unsafeInputs() {
    Directory d;
    std::string error;
    int init = 0, pub = 0;
    auto h = counters(init, pub);
    for (const auto& path : {d.path + "/missing", d.path + "/../", std::string()}) {
        InstallCoordinator c(path);
        check(!c.run("demo", kDigest, "op", h, error), "invalid directory");
    }
    check(::chmod(d.path.c_str(), 0755) == 0, "unsafe directory fixture");
    InstallCoordinator c(d.path);
    check(!c.run("demo", kDigest, "op", h, error), "reject public directory");
    check(::chmod(d.path.c_str(), 0700) == 0, "restore directory");
    Directory parent;
    check(::symlink(d.path.c_str(), (parent.path + "/alias").c_str()) == 0, "symlink fixture");
    InstallCoordinator alias(parent.path + "/alias/.");
    check(!alias.run("demo", kDigest, "op", h, error), "reject symlink ancestor");
    for (const auto& id : {"../demo", "a.b", "", "/demo"})
        check(!c.run(id, kDigest, "op", h, error), "invalid plugin id");
    check(!c.run("demo", std::string(64, 'A'), "op", h, error), "invalid digest");
    check(!c.run("demo", kDigest, "bad/op", h, error), "invalid operation");
    check(!c.run("demo", kDigest, "op", Hooks{}, error), "missing hooks");
    check(init == 0 && pub == 0, "unsafe inputs never invoke");
    // Both lock and record symlinks/FIFOs/modes/hard links are rejected.
    check(::symlink("missing", (d.path + "/.install.lock").c_str()) == 0, "lock symlink");
    check(!c.run("demo", kDigest, "op", h, error), "reject symlink lock");
    ::unlink((d.path + "/.install.lock").c_str());
    check(::symlink("missing", (d.path + "/demo.json").c_str()) == 0, "record symlink");
    check(!c.run("demo", kDigest, "op", h, error), "reject symlink record");
    ::unlink((d.path + "/demo.json").c_str());
    check(::mkfifo((d.path + "/demo.json").c_str(), 0600) == 0, "fifo fixture");
    check(!c.run("demo", kDigest, "op", h, error), "reject fifo without blocking");
    ::unlink((d.path + "/demo.json").c_str());
    writeRecord(d, fixture("prepared"));
    check(::chmod((d.path + "/demo.json").c_str(), 0644) == 0, "record mode fixture");
    check(!c.run("demo", kDigest, "op", h, error), "reject record mode");
    check(::chmod((d.path + "/demo.json").c_str(), 0600) == 0, "restore record mode");
    check(::link((d.path + "/demo.json").c_str(), (d.path + "/hard").c_str()) == 0, "hard link fixture");
    check(!c.run("demo", kDigest, "op", h, error), "reject hardlink record");
    ::unlink((d.path + "/hard").c_str());
    // Ownership checks are exercisable when the test is launched as root.
    if (::geteuid() == 0) {
        check(::chown((d.path + "/demo.json").c_str(), 1, 1) == 0, "foreign owner fixture");
        check(!c.run("demo", kDigest, "op", h, error), "reject foreign record owner");
        check(::chown((d.path + "/demo.json").c_str(), 0, 0) == 0, "restore record owner");
        check(::chown(d.path.c_str(), 1, 1) == 0, "foreign directory owner fixture");
        check(!c.run("demo", kDigest, "op", h, error), "reject foreign directory owner");
        check(::chown(d.path.c_str(), 0, 0) == 0, "restore directory owner");
    }
}
void strictSchema() {
    Directory d;
    InstallCoordinator c(d.path);
    int init = 0, pub = 0;
    std::string error;
    const auto good = fixture("prepared");
    auto duplicate = good;
    duplicate.insert(1, "\"id\":\"demo\",");
    auto unknown = good;
    unknown.insert(1, "\"unknown\":\"x\",");
    const std::vector<std::string> bad{
        "", "{}", "[]", good + " trailing", duplicate, unknown,
        fixture("invented"), fixture("needs_review", "raw secret"),
        fixture("completed", "initializing_failed"),
        std::string(65537, ' '), std::string(32000, '[') + std::string(32000, ']'),
        "{\"id\":{\"nested\":\"demo\"}}", "{\"id\":123}",
        "{\"id\":\"de\\u006do\"}", "{\"id\":\"demo\",}",
        "{\"id\":\"demo\",\"digest\":\"" + kDigest + "\",\"op\":\"op\",\"phase\":\"prepared\"}"
    };
    for (const auto& text : bad) {
        writeRecord(d, text);
        check(!c.read("demo", error) && error == "invalid_state_record", "reject malformed status");
        check(!c.run("demo", kDigest, "op", counters(init, pub), error), "reject malformed run");
        check(contents(d.path + "/demo.json") == text, "do not overwrite malformed journal");
    }
    check(init == 0 && pub == 0, "malformed never invokes hooks");
}
} // namespace

// Standalone POSIX test executable; intentionally not integrated with DB/Drogon.
int main() {
    try {
        normalAndRestart();
        failuresAndRetry();
        saveFailures();
        crashRecovery();
        locking();
        unsafeInputs();
        strictSchema();
    } catch (const std::exception& e) {
        std::cerr << "install_coordinator_test: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
