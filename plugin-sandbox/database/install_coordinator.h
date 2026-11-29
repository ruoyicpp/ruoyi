#pragma once

#include <functional>
#include <optional>
#include <string>

namespace plugindb {

struct InstallRecord {
    std::string id;
    std::string digest;
    std::string op;
    // prepared, initializing, database_ready, publishing, completed, needs_review
    std::string phase;
    // Empty, or a fixed sanitized error code identifying the failed phase.
    std::string error;
};

struct Hooks {
    // Must be idempotent. initialize also validates an already initialized database.
    std::function<bool(std::string&)> initialize;
    std::function<bool(std::string&)> publish;
};

// POSIX implementation; no database, HTTP framework, crypto, or JSON dependency.
// state_dir must already exist, be owned by geteuid(), have mode 0700, and
// have no symlink components. It is never created or chmod'ed by this class.
// All operations take a nonblocking process-wide directory journal lock. Hooks
// run under that lock; recursive calls (including read) fail rather than block.
class InstallCoordinator {
public:
    using Hooks = plugindb::Hooks;
    explicit InstallCoordinator(std::string state_dir);

    // IDs/operation IDs: 1..128 ASCII [A-Za-z0-9_-]; digest: lowercase SHA-256 hex.
    // Every accepted attempt, including completed/same-digest, calls both hooks.
    // An unfinished record blocks different digests, even with a different op.
    bool run(const std::string& plugin_id, const std::string& package_digest,
             const std::string& operation_id, const Hooks& hooks, std::string& error);

    // nullopt + empty error means absent; nullopt + nonempty error means failure.
    std::optional<InstallRecord> read(const std::string& plugin_id, std::string& error);

private:
    std::string state_dir_;
    // Narrow deterministic fault seam, accessible only by the test peer.
    friend struct InstallCoordinatorTestAccess;
    std::function<bool(const std::string& phase)> before_save_;
};

} // namespace plugindb
