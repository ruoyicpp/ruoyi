// Linux-only, Drogon-free. Link the existing ruoyi_sandbox static target manually.
// No sandbox process, isolation bypass or build-system change is required.
#include "../supervisor/sandbox_manager.h"
#include "../supervisor/log_collector.h"
#include "../common/ryerr.h"
#include "../common/json.h"
#include <sys/socket.h>
#include <unistd.h>
#include <stdexcept>
#include <string>
#include <cstdio>

namespace supervisor {
struct ReloadReceiptTestAccess {
    static void add(SandboxManager& m, const std::string& id, int fd) {
        SandboxRec r;
        r.id = id; r.gen = 1; r.pid = -1; r.state = SbState::Running; r.ctl_fd = fd;
        m.recs_.push_back(std::move(r));
        // A positive non-process sentinel enables querying Pending; cleanup clears it.
        m.recs_.back().pid = 2147483647;
    }
    static void drain(SandboxManager& m) { m.drainEnvelopes(); }
    static void nextGen(SandboxManager& m) { ++m.recs_[0].gen; }
    static void cleanup(SandboxManager& m) {
        for (auto& r : m.recs_) {
            r.pid = -1;
            if (r.ctl_fd >= 0) ::close(r.ctl_fd);
            r.ctl_fd = -1;
        }
    }
};
}

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Fixture {
    supervisor::LogCollector collector{"/tmp"};
    supervisor::SandboxManager manager{"test", "/tmp", collector};
    int peer[2] = {-1, -1};
    Fixture() {
        for (int i = 0; i < 2; ++i) {
            int sv[2];
            require(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
            peer[i] = sv[1];
            supervisor::ReloadReceiptTestAccess::add(manager, i == 0 ? "a" : "b", sv[0]);
        }
    }
    ~Fixture() {
        supervisor::ReloadReceiptTestAccess::cleanup(manager);
        for (int fd : peer) if (fd >= 0) ::close(fd);
    }
    std::string command(int index = 0) {
        char buf[1024];
        ssize_t n = ::recv(peer[index], buf, sizeof(buf), MSG_DONTWAIT);
        require(n > 0, "expected command");
        return std::string(buf, static_cast<size_t>(n));
    }
    void reply(int index, const std::string& id, int rc, const std::string& claimed = "a") {
        auto p = ryjson::Value::makeObject();
        p.set("op", ryjson::Value::makeString("reload"));
        p.set("operation_id", ryjson::Value::makeString(id));
        p.set("plugin_id", ryjson::Value::makeString(claimed));
        p.set("rc", ryjson::Value::makeNumber(rc));
        p.set("report", ryjson::Value::makeString("actual report"));
        std::string wire = ryerr::encode(0, 0, "", ryjson::dump(p));
        // Fragment the envelope to exercise stream reassembly.
        require(::send(peer[index], wire.data(), 9, MSG_NOSIGNAL) == 9, "send header");
        supervisor::ReloadReceiptTestAccess::drain(manager);
        require(::send(peer[index], wire.data() + 9, wire.size() - 9, MSG_NOSIGNAL) ==
                static_cast<ssize_t>(wire.size() - 9), "send body");
        supervisor::ReloadReceiptTestAccess::drain(manager);
    }
};
}

int main() {
    using supervisor::ReloadState;
    try {
        Fixture f;
        std::string err;
        require(f.manager.requestReload("a", "manual", "a1", err), "request");
        require(f.command() == "RELOAD_ID a1 manual\n", "wire command");
        require(f.manager.reloadReceipt("a", "a1").state == ReloadState::Pending, "pending");
        require(!f.manager.requestReload("a", "again", "a1", err), "duplicate rejected");
        char unused;
        require(::recv(f.peer[0], &unused, 1, MSG_DONTWAIT) < 0, "duplicate not resent");
        f.reply(1, "a1", 0, "a");
        require(f.manager.reloadReceipt("a", "a1").state == ReloadState::Pending,
                "other plugin cannot complete receipt");
        f.reply(0, "a1", -7);
        auto result = f.manager.reloadReceipt("a", "a1");
        require(result.state == ReloadState::Failed && result.rc == -7 &&
                result.report == "\"actual report\"", "actual failure report");
        f.reply(0, "a1", 0);
        require(f.manager.reloadReceipt("a", "a1").rc == -7, "terminal immutable");
        require(f.manager.requestReload("a", "", "a2", err), "empty reason allowed");
        f.command(); f.reply(0, "a2", 0);
        require(f.manager.reloadReceipt("a", "a2").state == ReloadState::Succeeded, "success");
        require(!f.manager.requestReload("a", "bad\nQUIT", "a3", err), "newline rejected");
        require(!f.manager.requestReload("a", "bad\r", "a3", err), "CR rejected");
        require(!f.manager.requestReload("a", std::string("x\0y", 3), "a3", err), "NUL rejected");
        require(!f.manager.requestReload("a", std::string(513, 'x'), "a3", err), "long reason rejected");
        require(!f.manager.requestReload("a", "x", "not-hex", err), "unsafe ID rejected");
        require(!f.manager.sendReload("a", "x\nQUIT"), "legacy injection rejected");
        require(f.manager.sendReload("a", "legacy"), "legacy supported");
        require(f.command() == "RELOAD legacy\n", "legacy wire");
        supervisor::ReloadReceiptTestAccess::nextGen(f.manager);
        require(f.manager.reloadReceipt("a", "a1").state == ReloadState::Unknown, "old generation unknown");
        require(f.manager.requestReload("a", "new", "b1", err), "new generation request");
        f.command(); f.reply(0, "a1", 0);
        require(f.manager.reloadReceipt("a", "b1").state == ReloadState::Pending, "old ID cannot complete new");
        ::close(f.peer[0]); f.peer[0] = -1;
        supervisor::ReloadReceiptTestAccess::drain(f.manager);
        require(f.manager.reloadReceipt("a", "b1").state == ReloadState::Unknown, "EOF unknown");
        // All-pending bound rejects rather than silently evicting active work.
        Fixture capacity;
        for (int i = 0; i < 128; ++i) {
            char id[16]; std::snprintf(id, sizeof(id), "%x", i);
            require(capacity.manager.requestReload("a", "x", id, err), "capacity insert");
            capacity.command();
        }
        require(!capacity.manager.requestReload("a", "x", "ffff", err), "bounded pending");
        capacity.reply(0, "0", 0);
        require(capacity.manager.requestReload("a", "x", "ffff", err), "evict terminal");
        require(capacity.manager.reloadReceipt("a", "0").state == ReloadState::Unknown, "evicted unknown");
        // Closed-peer send must not terminate the host through SIGPIPE.
        ::close(capacity.peer[1]); capacity.peer[1] = -1;
        require(!capacity.manager.requestReload("b", "x", "ff", err), "closed-peer send fails");
        std::puts("reload_receipt_test passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "reload_receipt_test: %s\n", e.what());
        return 1;
    }
}
