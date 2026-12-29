#include "plugin_catalog.h"
#include "install_gate.h"
#include "../common/json.h"
#include "../common/hmac.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace supervisor {
namespace {
namespace fs = std::filesystem;
using RouteKey = std::pair<std::string, std::string>;

bool validId(const std::string& id) {
    if (id.size() < 2 || id.size() > 32 || id[0] < 'a' || id[0] > 'z') return false;
    for (char c : id)
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_' && c != '-') return false;
    return true;
}

bool validPath(const std::string& path) {
    if (path.empty() || path[0] != '/' || path.size() > 64 ||
        path.find("..") != std::string::npos || path.find("//") != std::string::npos) return false;
    // Literal ASCII URI paths only: no percent-encoding, parameters, query,
    // fragment, backslash, control bytes or router pattern metacharacters.
    for (char c : path)
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
            !(c >= '0' && c <= '9') && c != '/' && c != '_' && c != '-' && c != '.' && c != '~') return false;
    std::size_t pos = 1;
    while (pos <= path.size()) {
        const auto end = path.find('/', pos);
        if (path.substr(pos, end == std::string::npos ? end : end - pos) == ".") return false;
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return true;
}

bool nonblank(const std::string& text) {
    if (text.empty() || text.size() > 256) return false;
    for (unsigned char c : text) if (c <= 32 || c == 127) return false;
    return true;
}

bool uniqueKeys(const ryjson::Value& v) {
    std::set<std::string> keys;
    for (const auto& item : v.obj) if (!keys.insert(item.first).second) return false;
    return true;
}

// Bound ryjson's recursive parser before invoking it. Also reject duplicate keys
// throughout the resulting tree, including fields interpreted by install_gate.
bool boundedJson(const std::string& raw) {
    unsigned depth = 0;
    bool string = false, escape = false;
    for (char c : raw) {
        if (string) {
            if (escape) escape = false;
            else if (c == '\\') escape = true;
            else if (c == '"') string = false;
        } else if (c == '"') string = true;
        else if (c == '{' || c == '[') { if (++depth > 32) return false; }
        else if (c == '}' || c == ']') { if (depth == 0) return false; --depth; }
    }
    return !string && depth == 0;
}
bool uniqueTree(const ryjson::Value& v) {
    if (!uniqueKeys(v)) return false;
    for (const auto& item : v.obj) if (!uniqueTree(item.second)) return false;
    for (const auto& item : v.arr) if (!uniqueTree(item)) return false;
    return true;
}

void checkRoot(const fs::path& root) {
    // Check every ancestor too: canonicalization alone would silently follow links.
    fs::path current;
    for (const auto& component : root) {
        current /= component;
        const auto status = fs::symlink_status(current);
        if (fs::is_symlink(status) || !fs::is_directory(status))
            throw std::runtime_error("root contains symlink or non-directory: " + current.generic_string());
    }
}

bool inspectPackage(const fs::path& dir, const CatalogLimits& limits, std::string& error) {
    std::uintmax_t total = 0;
    std::size_t count = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (++count > limits.package_files) { error = "package file count exceeds limit"; return false; }
        auto status = e.symlink_status();
        // Flat packages only: this also prevents gate ancillary files escaping
        // through nested paths or devices/FIFOs. Never open an unchecked entry.
        if (!fs::is_regular_file(status) || fs::is_symlink(status)) {
            error = "package contains symlink or non-regular entry: " + e.path().filename().string(); return false;
        }
        const auto size = e.file_size();
        if (size > limits.file_bytes || total > limits.package_bytes || size > limits.package_bytes - total) {
            error = "package file/total size exceeds limit"; return false;
        }
        total += size;
        const auto name = e.path().filename().string();
        if ((name == "manifest.json" || name == "schema.json") && size > limits.manifest_bytes) {
            error = name + " exceeds JSON size limit"; return false;
        }
        if (name == "schema.json") {
            std::ifstream input(e.path(), std::ios::binary);
            std::string raw;
            char c;
            while (input.get(c)) {
                if (raw.size() >= limits.manifest_bytes) { error = "schema.json exceeds limit"; return false; }
                raw += c;
            }
            if (!input.eof()) throw std::runtime_error("cannot read schema.json");
            if (!boundedJson(raw)) { error = "schema.json nesting exceeds limit or malformed"; return false; }
        }
    }
    return true;
}

bool readManifest(const fs::path& path, std::size_t limit, std::string& raw, std::string& error) {
    if (!fs::is_regular_file(fs::symlink_status(path))) { error = "manifest.json missing or not regular"; return false; }
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open manifest: " + path.generic_string());
    char buffer[4096];
    while (file) {
        file.read(buffer, sizeof(buffer));
        const auto n = static_cast<std::size_t>(file.gcount());
        if (raw.size() > limit || n > limit - raw.size()) { error = "manifest.json exceeds size limit"; return false; }
        raw.append(buffer, n);
    }
    if (!file.eof()) throw std::runtime_error("cannot read manifest: " + path.generic_string());
    return true;
}

fs::path checkedRoot(const std::string& configured) {
    if (configured.empty()) throw std::runtime_error("catalog root is empty");
    const auto root = fs::absolute(fs::path(configured));
    for (const auto& part : root)
        if (part == "..") throw std::runtime_error("root may not contain '..'");
    checkRoot(root);
    return root;
}

CatalogPlugin inspectCandidate(const fs::path& dir, const CatalogLimits& limits) {
    CatalogPlugin p;
    p.id = dir.filename().string();
    p.directory = dir.generic_string();
    p.so_path = (dir / (p.id + ".so")).generic_string();
    p.state = CatalogState::Invalid;
    const auto status = fs::symlink_status(dir);
    if (fs::is_symlink(status)) p.invalid_reason = "symlink package directory rejected";
    else if (!fs::is_directory(status)) p.invalid_reason = "package directory missing or not directory";
    else if (!validId(p.id)) p.invalid_reason = "invalid directory id";
    else if (inspectPackage(dir, limits, p.invalid_reason)) {
        const auto so_status = fs::symlink_status(fs::path(p.so_path));
        if (!fs::is_regular_file(so_status) || fs::is_symlink(so_status)) p.invalid_reason = "plugin .so missing or not regular";
        else {
            std::string raw;
            CatalogPlugin parsed;
            if (readManifest(dir / "manifest.json", limits.manifest_bytes, raw, p.invalid_reason) &&
                PluginCatalog::parseManifest(raw, p.id, parsed, p.invalid_reason, limits)) {
                parsed.directory = p.directory;
                parsed.so_path = p.so_path;
                p = std::move(parsed);
            }
        }
    }
    return p;
}

bool validateGate(CatalogPlugin& p, const std::string& secret,
                  const std::vector<std::string>& ids) {
    if (p.state != CatalogState::Staged) return false;
    std::string error;
    if (checkInstallPackage(p.so_path, secret, ids, error, &p.warnings) == GateResult::kPass) return true;
    p.state = CatalogState::Invalid;
    p.invalid_reason = error.empty() ? "install gate rejected package" : error;
    return false;
}

// Hash all flat package bytes, not just the signed manifest: a changed .so,
// ancillary file, filename or signature must invalidate a prepared candidate.
// Streaming reads remain bounded even if a file grows after its stat.
std::string packageDigest(const fs::path& dir, const CatalogLimits& limits) {
    std::string error;
    if (!inspectPackage(dir, limits, error)) throw std::runtime_error(error);
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (files.size() >= limits.package_files) throw std::runtime_error("package file count exceeds limit");
        files.push_back(e.path());
    }
    std::sort(files.begin(), files.end());
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("cannot initialize package digest");
    auto update = [&](const void* data, std::size_t size) {
        if (EVP_DigestUpdate(ctx.get(), data, size) != 1) throw std::runtime_error("package digest failed");
    };
    std::uintmax_t total = 0;
    for (const auto& path : files) {
        const auto status = fs::symlink_status(path);
        if (!fs::is_regular_file(status) || fs::is_symlink(status)) throw std::runtime_error("package entry changed type");
        const auto size = fs::file_size(path);
        if (size > limits.file_bytes || total > limits.package_bytes || size > limits.package_bytes - total)
            throw std::runtime_error("package file/total size exceeds limit");
        total += size;
        const auto name = path.filename().generic_string();
        const auto header = std::to_string(name.size()) + ":" + name + ":" + std::to_string(size) + ":";
        update(header.data(), header.size());
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("cannot open package file");
        std::uintmax_t read = 0;
        char buffer[4096];
        while (input) {
            input.read(buffer, sizeof(buffer));
            const auto n = static_cast<std::size_t>(input.gcount());
            if (read > size || n > size - read) throw std::runtime_error("package file changed size");
            read += n;
            update(buffer, n);
        }
        if (!input.eof() || read != size) throw std::runtime_error("cannot read stable package file");
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest, &size) != 1) throw std::runtime_error("package digest failed");
    // install_coordinator 持久化 digest 到 JSON journal 并要求 64 位小写 hex；
    // 裸二进制摘要既通不过 digest() 校验也无法安全写入 JSON。
    return rycrypto::hexEncode(std::string(reinterpret_cast<const char*>(digest), size));
}
} // namespace

std::optional<CatalogPlugin> CatalogSnapshot::get(const std::string& id) const {
    for (const auto& p : plugins) if (p.id == id) return p;
    return std::nullopt;
}
std::optional<CatalogRouteMatch> CatalogSnapshot::findRoute(const std::string& plugin_id, const std::string& method, const std::string& path) const {
    for (const auto& p : plugins) {
        if (p.id != plugin_id || p.state != CatalogState::Staged) continue;
        for (const auto& r : p.routes)
            if (r.method == method && r.path == path) return CatalogRouteMatch{p.id, r};
    }
    return std::nullopt;
}

PluginCatalog::PluginCatalog(std::string root, std::string secret, CatalogLimits limits)
    : root_(std::move(root)), secret_(std::move(secret)), limits_(limits),
      snapshot_(std::make_shared<const CatalogSnapshot>()) {}

std::shared_ptr<const CatalogSnapshot> PluginCatalog::snapshot() const {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    return snapshot_;
}
std::optional<CatalogPlugin> PluginCatalog::get(const std::string& id) const { return snapshot()->get(id); }
std::optional<CatalogRouteMatch> PluginCatalog::findRoute(const std::string& plugin_id, const std::string& method, const std::string& path) const {
    return snapshot()->findRoute(plugin_id, method, path);
}

bool PluginCatalog::parseManifest(const std::string& json, const std::string& directory_id,
                                  CatalogPlugin& out, std::string& error, CatalogLimits limits) {
    error.clear();
    auto fail = [&](const std::string& reason) { error = reason; return false; };
    if (!validId(directory_id)) return fail("invalid directory id");
    if (json.size() > limits.manifest_bytes || !boundedJson(json)) return fail("manifest size/nesting invalid");
    ryjson::Value m;
    if (!ryjson::parse(json, m) || !m.isObject() || !uniqueTree(m)) return fail("invalid manifest JSON or duplicate key");
    const auto* id = m.find("id");
    if (!id || !id->isString() || !validId(id->str) || id->str != directory_id) return fail("manifest id does not match directory id");
    CatalogPlugin parsed;
    parsed.id = directory_id;
    if (const auto* version = m.find("version")) {
        if (!version->isString()) return fail("version must be string");
        parsed.version = version->str;
    }
    const auto* routes = m.find("routes");
    if (!routes || !routes->isArray() || routes->arr.size() > limits.routes) return fail("routes must be an explicit bounded array");
    static const std::set<std::string> methods = {"GET", "POST", "PUT", "DELETE", "PATCH", "HEAD", "OPTIONS"};
    std::set<RouteKey> seen;
    for (const auto& value : routes->arr) {
        if (!value.isObject()) return fail("route must be object");
        const auto* method = value.find("method");
        const auto* path = value.find("path");
        const auto* auth = value.find("auth");
        const auto* perm = value.find("perm");
        if (!method || !method->isString() || !methods.count(method->str)) return fail("invalid route method");
        if (!path || !path->isString() || !validPath(path->str)) return fail("invalid literal route path");
        if (perm && (!perm->isString() || (!perm->str.empty() && !nonblank(perm->str)))) return fail("invalid route perm");
        CatalogRoute route;
        route.method = method->str;
        route.path = path->str;
        route.perm = perm ? perm->str : "";
        if (!auth) {
            if (route.perm.empty()) return fail("route auth missing and no permission to infer");
            route.auth = CatalogAuth::Permission;
            parsed.warnings.push_back("route auth inferred permission: " + route.method + " " + route.path);
        } else {
            if (!auth->isString()) return fail("route auth must be string");
            if (auth->str == "public") route.auth = CatalogAuth::Public;
            else if (auth->str == "login") route.auth = CatalogAuth::Login;
            else if (auth->str == "permission") route.auth = CatalogAuth::Permission;
            else return fail("unknown route auth");
        }
        if (route.auth == CatalogAuth::Permission && route.perm.empty()) return fail("permission route requires nonempty perm");
        if (!seen.emplace(route.method, route.path).second) return fail("duplicate method+path route");
        parsed.routes.push_back(std::move(route));
    }
    out = std::move(parsed);
    return true;
}

CatalogSnapshot PluginCatalog::mergeSnapshots(const CatalogSnapshot& previous,
                                               const CatalogSnapshot& scanned,
                                               const std::set<std::string>& pinned_ids) {
    CatalogSnapshot merged;
    merged.generation = previous.generation + 1;
    std::set<std::string> retained;
    for (const auto& p : previous.plugins) {
        if (pinned_ids.count(p.id)) {
            merged.plugins.push_back(p);
            retained.insert(p.id);
        }
    }
    for (const auto& p : scanned.plugins)
        if (!retained.count(p.id)) merged.plugins.push_back(p);
    std::sort(merged.plugins.begin(), merged.plugins.end(),
              [](const CatalogPlugin& a, const CatalogPlugin& b) { return a.id < b.id; });
    return merged;
}

bool PluginCatalog::prepare(const std::string& id, PreparedPlugin& out, std::string& error) {
    std::lock_guard<std::mutex> lock(scan_mutex_);
    return prepareLocked(id, out, error);
}

bool PluginCatalog::prepareLocked(const std::string& id, PreparedPlugin& out, std::string& error) {
    error.clear();
    if (!validId(id)) { error = "invalid directory id"; return false; }
    try {
        const auto dir = checkedRoot(root_) / id;
        // Digest both sides of validation to reject observed concurrent changes.
        // Path-based I/O still has TOCTOU windows; this is not a filesystem lease.
        auto plugin = inspectCandidate(dir, limits_);
        if (plugin.state != CatalogState::Staged) { error = plugin.invalid_reason; return false; }
        const auto digest = packageDigest(dir, limits_);
        std::vector<std::string> ids;
        for (const auto& p : snapshot()->plugins)
            if (p.state == CatalogState::Staged) ids.push_back(p.id);
        ids.push_back(id);
        // Parse again after the first digest so the captured metadata is bracketed.
        plugin = inspectCandidate(dir, limits_);
        if (!validateGate(plugin, secret_, ids)) { error = plugin.invalid_reason; return false; }
        if (digest != packageDigest(dir, limits_)) { error = "package changed during validation"; return false; }
        PreparedPlugin prepared;
        prepared.plugin_ = std::move(plugin);
        prepared.catalog_identity_ = identity_;
        prepared.package_digest_ = digest;
        out = std::move(prepared);
        return true;
    } catch (const std::exception& e) {
        error = std::string("catalog prepare failed: ") + e.what();
        return false;
    }
}

bool PluginCatalog::publish(const PreparedPlugin& candidate, std::string& error) {
    return publish(candidate, [](const CatalogPlugin&, std::string&) { return true; }, error);
}

bool PluginCatalog::publish(const PreparedPlugin& candidate,
                            const std::function<bool(const CatalogPlugin&, std::string&)>& before_publish,
                            std::string& error) {
    std::lock_guard<std::mutex> lock(scan_mutex_);
    error.clear();
    if (!before_publish) { error = "publication callback is empty"; return false; }
    if (candidate.catalog_identity_ != identity_ || candidate.plugin_.state != CatalogState::Staged) {
        error = "candidate was not prepared by this catalog";
        return false;
    }
    PreparedPlugin current;
    if (!prepareLocked(candidate.plugin_.id, current, error)) return false;
    if (current.package_digest_ != candidate.package_digest_) {
        error = "prepared package changed; prepare again";
        return false;
    }
    // All mutators use scan_mutex_; readers retain the old immutable snapshot.
    auto next = std::make_shared<CatalogSnapshot>(*snapshot());
    auto entry = std::find_if(next->plugins.begin(), next->plugins.end(),
                              [&](const CatalogPlugin& p) { return p.id == candidate.plugin_.id; });
    if (entry == next->plugins.end()) next->plugins.push_back(candidate.plugin_);
    else *entry = candidate.plugin_;
    ++next->generation;
    std::sort(next->plugins.begin(), next->plugins.end(),
              [](const CatalogPlugin& a, const CatalogPlugin& b) { return a.id < b.id; });
    std::shared_ptr<const CatalogSnapshot> published = std::move(next);
    {
        // Acquire every catalog lock before allowing manager policy to change.
        // No allocation, I/O or potentially throwing lock acquisition afterwards.
        std::lock_guard<std::mutex> snapshot_lock(snapshot_mutex_);
        try {
            if (!before_publish(candidate.plugin_, error)) {
                if (error.empty()) error = "publication callback rejected package";
                return false;
            }
        } catch (const std::exception& e) {
            error = std::string("publication callback failed: ") + e.what();
            return false;
        } catch (...) {
            error = "publication callback failed";
            return false;
        }
        snapshot_.swap(published);
    }
    error.clear();
    return true;
}

bool PluginCatalog::scan(std::string& error) {
    return scan(error, {});
}

bool PluginCatalog::scan(std::string& error, const std::set<std::string>& pinned_ids) {
    std::lock_guard<std::mutex> scan_lock(scan_mutex_);
    error.clear();
    const auto previous = snapshot();
    // Only ids backed by an existing entry are protected. Keep the entire entry,
    // not merely routes: state, warnings and version are also immutable policy.
    const auto retained = mergeSnapshots(*previous, CatalogSnapshot{}, pinned_ids);
    std::set<std::string> retained_ids;
    for (const auto& p : retained.plugins) retained_ids.insert(p.id);
    try {
        const auto root = checkedRoot(root_);
        auto next = std::make_shared<CatalogSnapshot>();
        std::vector<fs::path> entries;
        for (const auto& e : fs::directory_iterator(root)) {
            if (entries.size() >= limits_.root_entries) throw std::runtime_error("catalog root entry limit exceeded");
            entries.push_back(e.path());
        }
        std::sort(entries.begin(), entries.end());
        for (const auto& dir : entries) {
            // Do not stat/open a changed pinned package, even if replaced by a
            // symlink or a non-directory. The previous entry remains authoritative.
            if (retained_ids.count(dir.filename().string())) continue;
            const auto status = fs::symlink_status(dir);
            if (!fs::is_directory(status) && !fs::is_symlink(status)) continue;
            next->plugins.push_back(inspectCandidate(dir, limits_));
        }
        std::vector<std::string> ids;
        for (const auto& p : retained.plugins) if (p.state == CatalogState::Staged) ids.push_back(p.id);
        for (const auto& p : next->plugins) if (p.state == CatalogState::Staged) ids.push_back(p.id);
        for (auto& p : next->plugins) validateGate(p, secret_, ids);
        auto published = std::make_shared<const CatalogSnapshot>(mergeSnapshots(*previous, *next, pinned_ids));
        {
            std::lock_guard<std::mutex> lock(snapshot_mutex_);
            snapshot_ = std::move(published);
        }
        return true;
    } catch (const std::exception& e) {
        error = std::string("catalog scan failed: ") + e.what();
        return false;
    }
}

} // namespace supervisor
