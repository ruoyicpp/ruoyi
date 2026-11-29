#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace supervisor {

enum class CatalogAuth { Public, Login, Permission };
enum class CatalogState { Staged, Invalid };

struct CatalogRoute {
    std::string method;
    std::string path;
    CatalogAuth auth = CatalogAuth::Permission;
    std::string perm;
};

struct CatalogPlugin {
    std::string id;
    std::string directory;
    std::string so_path;
    std::string version;
    CatalogState state = CatalogState::Staged;
    std::string invalid_reason;
    std::vector<std::string> warnings;
    std::vector<CatalogRoute> routes;
};

struct CatalogRouteMatch {
    std::string plugin_id;
    CatalogRoute route;
};

struct CatalogSnapshot {
    std::uint64_t generation = 0;
    // Includes invalid packages for diagnostics. Invalid routes are never indexed.
    std::vector<CatalogPlugin> plugins;
    std::optional<CatalogPlugin> get(const std::string& id) const;
    // Exact, case-sensitive method + path; no normalization, wildcard or fallback.
    // A match is a declaration, NOT authorization to start or dispatch a plugin.
    std::optional<CatalogRouteMatch> findRoute(const std::string& plugin_id,
                                              const std::string& method,
                                              const std::string& path) const;
};

struct CatalogLimits {
    std::size_t manifest_bytes = 256 * 1024;
    std::uintmax_t file_bytes = 64 * 1024 * 1024;
    std::uintmax_t package_bytes = 128 * 1024 * 1024;
    std::size_t package_files = 64;
    std::size_t root_entries = 1024;
    std::size_t routes = 256;
};

// Only PluginCatalog can populate a candidate. Copies retain immutable validated
// metadata and a lifetime-safe catalog identity; default candidates cannot publish.
class PreparedPlugin {
public:
    const CatalogPlugin& plugin() const { return plugin_; }
    const std::string& digest() const { return package_digest_; }
private:
    friend class PluginCatalog;
    CatalogPlugin plugin_;
    std::shared_ptr<const void> catalog_identity_;
    std::string package_digest_;
};

class PluginCatalog {
public:
    explicit PluginCatalog(std::string root, std::string secret,
                           CatalogLimits limits = {});
    // Serialized scans; readers keep immutable snapshots. A root/scan I/O error
    // returns false and leaves the previous snapshot untouched. Bad packages are
    // recorded as Invalid in a successful scan. No dlopen/spawn/autostart occurs.
    bool scan(std::string& error);
    // Existing pinned entries retain ALL previous policy/metadata, even if their
    // packages change or disappear. Unknown pins do not manufacture entries (a
    // package with that id may still be discovered and validated normally).
    bool scan(std::string& error, const std::set<std::string>& pinned_ids);

    // Validate only root/id, using the same package boundaries/parser/install gate
    // as scan. Never publishes; failure leaves out and the snapshot unchanged.
    bool prepare(const std::string& id, PreparedPlugin& out, std::string& error);
    // Standalone publication; caller owns stopped-state enforcement. Revalidates
    // package + digest; only this staged entry changes. Failures preserve the
    // snapshot. Disk rechecks do NOT eliminate TOCTOU.
    bool publish(const PreparedPlugin& candidate, std::string& error);
    // Recommended main-thread sequence: prepare, then publish with a callback
    // calling manager.stagePackage/prepareStoppedPackage for plugin.directory.
    // All revalidation and snapshot allocation finishes BEFORE the callback;
    // success is followed only by a noexcept snapshot swap. False/throw must leave
    // manager policy unchanged. Empty callback is rejected. Callback MUST NOT
    // reenter ANY catalog API (including snapshot/get); lock order is catalog
    // mutation -> catalog snapshot -> manager. No manager->catalog lock inversion.
    bool publish(const PreparedPlugin& candidate,
                 const std::function<bool(const CatalogPlugin&, std::string&)>& before_publish,
                 std::string& error);

    // Pure, signature/I/O-free merge of validated scan candidates. Existing pins
    // override candidates by id; absent pins are retained. Inputs are unchanged.
    // The returned snapshot advances previous.generation by one, as scan does.
    static CatalogSnapshot mergeSnapshots(const CatalogSnapshot& previous,
                                          const CatalogSnapshot& scanned,
                                          const std::set<std::string>& pinned_ids);
    std::shared_ptr<const CatalogSnapshot> snapshot() const;
    std::optional<CatalogPlugin> get(const std::string& id) const;
    std::optional<CatalogRouteMatch> findRoute(const std::string& plugin_id,
                                              const std::string& method,
                                              const std::string& path) const;

    // Pure validation only, not installation approval. On failure out is unchanged.
    // routes[] is mandatory (may be empty); unknown/malformed auth is fail-closed.
    static bool parseManifest(const std::string& json, const std::string& directory_id,
                              CatalogPlugin& out, std::string& error,
                              CatalogLimits limits = {});
private:
    bool prepareLocked(const std::string& id, PreparedPlugin& out, std::string& error);
    const std::shared_ptr<const void> identity_ = std::make_shared<const int>(0);
    const std::string root_;
    const std::string secret_;
    const CatalogLimits limits_;
    mutable std::mutex snapshot_mutex_;
    std::mutex scan_mutex_;
    std::shared_ptr<const CatalogSnapshot> snapshot_;
};

} // namespace supervisor
