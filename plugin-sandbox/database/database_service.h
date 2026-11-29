#pragma once
#include "native_driver.h"
#include "fair_gate.h"
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <thread>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace plugindb {
struct SourceConfig {
    ConnectionConfig endpoint{};
    std::string user, password_env, admin_user, admin_password_env;
};
struct Binding {
    std::string source;
    std::set<std::string> operations, collections;
};
struct ServiceConfig {
    bool enabled = false;
    std::string state_dir;
    std::map<std::string, SourceConfig> sources;
    // Backend name -> centrally selected source. Never grants plugin permission.
    std::map<std::string, std::string> defaults;
    std::map<std::string, Binding> plugins;
};
struct InstallationStatus {
    std::string state, version, error;
    size_t completed_steps = 0;
    bool needs_admin = false;
};
// Host-only API: ids are authenticated host identities, never request JSON.
// Execution owns a Session lock before entering the FIFO gate. Administrative
// operations quiesce execution; provision() must not call back into this service.
class DatabaseService {
public:
    DatabaseService() = default;
    ~DatabaseService();
    bool load(const std::string& path, std::string& error);
    bool start(std::string& error);
    void stop();
    void clear();
    bool enabled() const;
    bool authorized(const std::string& plugin_id) const;
    // Must be called by the main/installation thread with the trusted package root,
    // after load and before initialization. Neither path comes from a package manifest.
    bool validateStateDirectory(const std::string& package_root, std::string& error);
    bool bindPackage(const std::string& plugin_id, const std::string& manifest_raw, std::string& error);
    bool initializePackage(const std::string& plugin_id, const std::string& schema_raw,
                           const std::string& manifest_raw, std::string& error);
    std::optional<InstallationStatus> status(const std::string& plugin_id) const;
    std::string safeConfigJson() const;
    std::string sourcesJson() const;
    std::string statusJson(const std::string& plugin_id) const;
    std::string safeStatusJson(const std::string& plugin_id) const;
    bool probeSource(const std::string& name, std::string& error);
    Result execute(const std::string& plugin_id, const Request& request, bool read_only);
    // Host/main-thread compatible JSON snapshot: {used,max,active,waiting}.
    std::string poolStats() const;
private:
    friend struct TransactionMaintenanceTest;
    struct Session {
        FairGate sequence{1, 64}; // FIFO order among this plugin's callers.
        std::timed_mutex mutex;
        std::unique_ptr<NativeConnection> connection;
        bool in_tx = false;
        // Sticky until an explicit new begin succeeds; never reconnect a stale query.
        bool tx_expired = false;
        std::chrono::steady_clock::time_point tx_started{};
    };
    // Writer preference: administrative changes stop admitting new executions
    // before waiting for existing requests (including session/gate waiters).
    class ExecutionLease {
    public:
        explicit ExecutionLease(DatabaseService& service, bool try_only = false);
        explicit operator bool() const { return acquired_; }
        ~ExecutionLease();
        ExecutionLease(const ExecutionLease&) = delete;
        ExecutionLease& operator=(const ExecutionLease&) = delete;
    private:
        DatabaseService& service_;
        bool acquired_ = false;
    };
    class AdminLease {
    public:
        explicit AdminLease(DatabaseService& service);
        ~AdminLease();
        AdminLease(const AdminLease&) = delete;
        AdminLease& operator=(const AdminLease&) = delete;
    private:
        DatabaseService& service_;
    };
    struct Package {
        Binding binding;
        std::string manifest;
        InstallationStatus status;
    };
    bool credentials(const std::string& source, const std::string& plugin_id,
                     bool admin, ConnectionConfig& out) const;
    // Called with pool_mutex_ held and the target Session exclusively locked.
    bool reserveConnection(const std::shared_ptr<Session>& session, size_t slots = 1);
    void dropConnection(Session& session);
    static bool transactionDue(const Session& session, std::chrono::steady_clock::time_point now);
    // Caller holds Session::mutex, never pool_mutex_. Destruction runs without global locks.
    void expireTransaction(Session& session, std::chrono::steady_clock::time_point now);
    void maintainTransactions(std::chrono::steady_clock::time_point now);
    void maintenanceLoop();
    void joinMaintenance(); // Called with control_mutex_, before taking AdminLease.
    // Serialize start/stop/clear, including join; the worker never takes this mutex.
    std::mutex control_mutex_;
    std::mutex maintenance_mutex_;
    std::condition_variable maintenance_cv_;
    bool maintenance_stop_ = true;
    std::thread maintenance_thread_;
    mutable std::mutex lifecycle_mutex_;
    std::condition_variable lifecycle_cv_;
    size_t requests_ = 0, administrators_ = 0;
    bool administrating_ = false;
    mutable std::mutex mutex_;
    mutable std::mutex pool_mutex_;
    size_t used_ = 0;
    static constexpr size_t MaxConnections = 30;
    FairGate gate_;
    ServiceConfig config_;
    bool running_ = false, state_dir_validated_ = false;
    std::map<std::string, Package> packages_;
    std::map<std::string, std::shared_ptr<Session>> connections_;
};
} // namespace plugindb
