#include "database_service.h"
#include "provisioner.h"
#include "../common/json.h"
#include "../common/db_guard.h"
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <sys/stat.h>
namespace plugindb {
namespace {
using ryjson::Value;
namespace fs = std::filesystem;
bool idValid(const std::string& id) {
    if (id.size() < 2 || id.size() > 32 || id[0] < 'a' || id[0] > 'z') return false;
    for (char c : id) if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_' && c != '-') return false;
    return true;
}
void require(bool condition) { if (!condition) throw std::runtime_error("invalid database input"); }
std::string text(const Value& v, const char* key) {
    const auto* p = v.find(key); return p && p->isString() ? p->str : "";
}
bool unique(const Value& v) {
    std::set<std::string> keys;
    if (v.isObject()) for (const auto& p : v.obj) if (!keys.insert(p.first).second || !unique(p.second)) return false;
    if (v.isArray()) for (const auto& p : v.arr) if (!unique(p)) return false;
    return true;
}
Value parse(const std::string& raw) {
    require(raw.size() <= 256 * 1024);
    size_t depth = 0; bool quoted = false, escaped = false;
    for (char c : raw) {
        if (quoted) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') quoted = false; }
        else if (c == '"') quoted = true;
        else if (c == '[' || c == '{') require(++depth <= 32);
        else if ((c == ']' || c == '}') && depth) --depth;
    }
    Value v; require(ryjson::parse(raw, v) && v.isObject() && unique(v)); return v;
}
void keys(const Value& v, std::initializer_list<const char*> allowed) {
    require(v.isObject());
    for (const auto& p : v.obj) {
        bool found = false; for (const char* key : allowed) if (p.first == key) found = true;
        require(found);
    }
}
std::string backendName(Backend b) { return b == PostgreSQL ? "postgresql" : b == MySQL ? "mysql" : b == SQLite ? "sqlite" : "mongodb"; }
Backend backend(const std::string& s) {
    if (s == "postgresql") return PostgreSQL;
    if (s == "mysql") return MySQL;
    if (s == "sqlite") return SQLite;
    require(s == "mongodb"); return MongoDB;
}
bool plain(const std::string& s) { return !s.empty() && s.size() <= 256 && s.find('\0') == std::string::npos; }
struct TlsConfigError : std::runtime_error { using std::runtime_error::runtime_error; };
void tlsConfig(const Value& source, ConnectionConfig& c) {
    // Breaking compatibility intentionally: omission keeps verified TLS enabled,
    // including localhost. Plaintext requires explicit {"tls":{"required":false}}.
    if (const auto* tls = source.find("tls")) {
        keys(*tls, {"required", "ca_file", "cert_file", "key_file"});
        if (const auto* required = tls->find("required")) {
            require(required->type == Value::Type::Bool); c.tls_required = required->b;
        }
        for (const char* key : {"ca_file", "cert_file", "key_file"}) {
            const auto* field = tls->find(key);
            require(!field || (field->isString() && plain(field->str)));
        }
        c.tls_ca_file = text(*tls, "ca_file"); c.tls_cert_file = text(*tls, "cert_file");
        c.tls_key_file = text(*tls, "key_file");
    }
    if (!c.tls_required) {
        if (!c.tls_ca_file.empty() || !c.tls_cert_file.empty() || !c.tls_key_file.empty())
            throw TlsConfigError("TLS files require tls.required=true (no live policy changed)");
        return;
    }
    if (c.tls_ca_file.empty())
        throw TlsConfigError("TLS required: sources need tls.ca_file, including local endpoints; plaintext requires explicit tls.required=false (no live policy changed)");
    if (c.backend == MongoDB) {
        if (!c.tls_key_file.empty() && (c.tls_cert_file.empty() || c.tls_key_file != c.tls_cert_file))
            throw TlsConfigError("MongoDB TLS requires combined certificate/key PEM in tls.cert_file; separate tls.key_file unsupported (no live policy changed)");
    } else if (c.tls_cert_file.empty() != c.tls_key_file.empty()) {
        throw TlsConfigError("TLS client certificate and key must both be configured (no live policy changed)");
    }
}
bool envName(const std::string& s) {
    if (s.empty() || s.size() > 128 || (s[0] >= '0' && s[0] <= '9')) return false;
    for (char c : s) if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_') return false;
    return true;
}
std::string expand(std::string value, const std::string& id) {
    const std::string token = "{id}"; size_t pos = 0;
    while ((pos = value.find(token, pos)) != std::string::npos) { value.replace(pos, token.size(), id); pos += id.size(); }
    return value;
}
bool validTemplate(const std::string& value) {
    const auto expanded = expand(value, "sample");
    return plain(value) && expanded.find_first_of("{}") == std::string::npos;
}
bool within(const fs::path& child, const fs::path& parent) {
    auto c = child.begin();
    for (auto p = parent.begin(); p != parent.end(); ++p, ++c) if (c == child.end() || *p != *c) return false;
    return true;
}
struct ReservedSlots {
    size_t& used;
    size_t count;
    ~ReservedSlots() { used -= count; }
};
Result denied(const char* msg, int code = 5102) { Result r; r.code = code; r.error = msg; return r; }
Value statusValue(const InstallationStatus& s) {
    Value v = Value::makeObject();
    v.set("state", Value::makeString(s.state)); v.set("version", Value::makeString(s.version));
    v.set("error", Value::makeString(s.error)); v.set("needs_admin", Value::makeBool(s.needs_admin));
    v.set("completed_steps", Value::makeNumber(static_cast<double>(s.completed_steps))); return v;
}
}
DatabaseService::ExecutionLease::ExecutionLease(DatabaseService& service, bool try_only) : service_(service) {
    std::unique_lock<std::mutex> lock(service_.lifecycle_mutex_);
    if (try_only && (service_.administrating_ || service_.administrators_)) return;
    service_.lifecycle_cv_.wait(lock, [&] { return !service_.administrating_ && !service_.administrators_; });
    ++service_.requests_; acquired_ = true;
}
DatabaseService::ExecutionLease::~ExecutionLease() {
    if (!acquired_) return;
    std::lock_guard<std::mutex> lock(service_.lifecycle_mutex_);
    --service_.requests_; service_.lifecycle_cv_.notify_all();
}
DatabaseService::AdminLease::AdminLease(DatabaseService& service) : service_(service) {
    std::unique_lock<std::mutex> lock(service_.lifecycle_mutex_);
    ++service_.administrators_;
    service_.lifecycle_cv_.wait(lock, [&] { return !service_.administrating_ && !service_.requests_; });
    --service_.administrators_; service_.administrating_ = true;
}
DatabaseService::AdminLease::~AdminLease() {
    std::lock_guard<std::mutex> lock(service_.lifecycle_mutex_);
    service_.administrating_ = false; service_.lifecycle_cv_.notify_all();
}
void DatabaseService::dropConnection(Session& session) {
    if (session.connection) { session.connection.reset(); --used_; }
    session.in_tx = false;
}
bool DatabaseService::transactionDue(const Session& session, std::chrono::steady_clock::time_point now) {
    return session.in_tx && now - session.tx_started >= std::chrono::seconds(10);
}
void DatabaseService::expireTransaction(Session& session, std::chrono::steady_clock::time_point now) {
    if (!transactionDue(session, now)) return;
    std::unique_ptr<NativeConnection> retired;
    {
        std::lock_guard<std::mutex> pool(pool_mutex_);
        retired = std::move(session.connection);
        if (retired) --used_;
        session.in_tx = false;
        session.tx_expired = true;
    }
    // Closing the connection lets the database roll back. Do not issue a potentially
    // blocking rollback command, or destroy a native connection under a global lock.
    retired.reset();
}
void DatabaseService::maintainTransactions(std::chrono::steady_clock::time_point now) {
    // Administration quiesces both foreground execution and this scan. Never wait
    // for an administrator here: stop must be able to join the worker first.
    ExecutionLease execution(*this, true);
    if (!execution) return;
    std::vector<std::shared_ptr<Session>> sessions;
    {
        std::lock_guard<std::mutex> pool(pool_mutex_);
        for (const auto& item : connections_) sessions.push_back(item.second);
    }
    for (const auto& session : sessions) {
        // Release pool before taking a Session. Busy sessions are skipped, never
        // waited on; foreground reserveConnection uses pool + try-lock Session.
        std::unique_lock<std::timed_mutex> idle(session->mutex, std::try_to_lock);
        if (idle) expireTransaction(*session, now);
    }
}
void DatabaseService::maintenanceLoop() {
    std::unique_lock<std::mutex> lock(maintenance_mutex_);
    while (!maintenance_cv_.wait_for(lock, std::chrono::milliseconds(200), [&] { return maintenance_stop_; })) {
        lock.unlock();
        try { maintainTransactions(std::chrono::steady_clock::now()); }
        catch (...) { /* Allocation failure: retry on the next maintenance tick. */ }
        lock.lock();
    }
}
void DatabaseService::joinMaintenance() {
    {
        std::lock_guard<std::mutex> lock(maintenance_mutex_);
        maintenance_stop_ = true;
    }
    maintenance_cv_.notify_all();
    if (maintenance_thread_.joinable()) maintenance_thread_.join();
}
bool DatabaseService::reserveConnection(const std::shared_ptr<Session>& target, size_t slots) {
    for (auto& item : connections_) {
        if (used_ + slots <= MaxConnections) break;
        if (item.second == target) continue;
        auto& session = *item.second;
        std::unique_lock<std::timed_mutex> idle(session.mutex, std::try_to_lock);
        if (idle && !session.in_tx) dropConnection(session);
    }
    if (used_ + slots > MaxConnections) return false;
    used_ += slots; return true;
}
std::string DatabaseService::poolStats() const {
    std::lock_guard<std::mutex> lock(pool_mutex_);
    const auto stats = gate_.stats();
    Value value = Value::makeObject();
    value.set("used", Value::makeNumber(static_cast<double>(used_)));
    value.set("max", Value::makeNumber(30));
    value.set("active", Value::makeNumber(static_cast<double>(stats.active)));
    value.set("waiting", Value::makeNumber(static_cast<double>(stats.waiting)));
    return ryjson::dump(value);
}
DatabaseService::~DatabaseService() { stop(); }
bool DatabaseService::load(const std::string& path, std::string& error) {
    AdminLease admin(*this);
    std::lock_guard<std::mutex> pool(pool_mutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) { error = "stop database service before reload"; return false; }
    try {
        const auto absolute = fs::absolute(path);
        for (auto p = absolute; !p.empty();) {
            require(!fs::is_symlink(fs::symlink_status(p)));
            const auto parent = p.parent_path(); if (parent == p) break; p = parent;
        }
        require(fs::is_regular_file(absolute) && fs::file_size(absolute) <= 256 * 1024);
        struct stat permissions{};
        require(!::stat(path.c_str(), &permissions) && !(permissions.st_mode & (S_IWGRP | S_IWOTH)));
        std::ifstream file(path, std::ios::binary); require(file.is_open());
        std::string raw((std::istreambuf_iterator<char>(file)), {}); require(!file.bad());
        const auto root = parse(raw);
        keys(root, {"version", "enabled", "state_dir", "sources", "defaults", "plugins"});
        const auto* version = root.find("version"); const auto* active = root.find("enabled");
        require(version && version->isNumber() && version->num == 1 && active && active->type == Value::Type::Bool);
        ServiceConfig next; next.enabled = active->b; next.state_dir = text(root, "state_dir");
        require(plain(next.state_dir) && fs::path(next.state_dir).is_absolute());
        const auto* sources = root.find("sources"); const auto* plugins = root.find("plugins"); const auto* defaults = root.find("defaults");
        require(sources && sources->isObject() && sources->obj.size() <= 32 && plugins && plugins->isObject() && plugins->obj.size() <= 200);
        for (const auto& pair : sources->obj) {
            const auto& v = pair.second;
            keys(v, {"type", "host", "port", "database", "user", "password_env", "admin_user", "admin_password_env", "tls"});
            for (const char* key : {"type", "host", "database", "user", "password_env", "admin_user", "admin_password_env"}) {
                const auto* field = v.find(key); require(!field || field->isString());
            }
            SourceConfig s; auto& c = s.endpoint; c.backend = backend(text(v, "type"));
            if (c.backend == SQLite) {
                c.database = text(v, "database"); c.host.clear(); c.port = 0; c.tls_required = false;
                require(idValid(pair.first) && plain(c.database) && fs::path(c.database).is_absolute() &&
                        c.database.find("{id}") != std::string::npos && !v.find("password_env") && !v.find("user") && !v.find("tls"));
                next.sources.emplace(pair.first, std::move(s));
                continue;
            }
            tlsConfig(v, c);
            c.host = text(v, "host"); c.database = text(v, "database"); const auto* port = v.find("port");
            require(idValid(pair.first) && plain(c.host) && validTemplate(c.database) && port && port->isNumber() && port->num >= 1 && port->num <= 65535 && std::floor(port->num) == port->num);
            c.port = static_cast<int>(port->num);
            s.user = text(v, "user"); s.password_env = text(v, "password_env");
            s.admin_user = text(v, "admin_user"); s.admin_password_env = text(v, "admin_password_env");
            require(validTemplate(s.user) && envName(s.password_env));
            require((s.admin_user.empty() && s.admin_password_env.empty()) || (plain(s.admin_user) && s.admin_user.find_first_of("{}") == std::string::npos && envName(s.admin_password_env)));
            next.sources.emplace(pair.first, std::move(s));
        }
        if (defaults) {
            keys(*defaults, {"postgresql", "mysql", "mongodb", "sqlite"});
            for (const auto& p : defaults->obj) {
                require(p.second.isString() && next.sources.count(p.second.str) && backendName(next.sources.at(p.second.str).endpoint.backend) == p.first);
                next.defaults.emplace(p.first, p.second.str);
            }
        }
        for (const auto& p : plugins->obj) {
            keys(p.second, {"source", "operations", "collections"}); require(idValid(p.first));
            Binding b; b.source = text(p.second, "source");
            require(!p.second.find("source") || (p.second.find("source")->isString() && next.sources.count(b.source)));
            const auto* ops = p.second.find("operations"); require(ops && ops->isArray() && ops->arr.size() <= 8);
            const std::set<std::string> all{"query", "execute", "begin", "commit", "rollback", "find", "insert", "update", "delete"};
            for (const auto& op : ops->arr) require(op.isString() && all.count(op.str) && b.operations.insert(op.str).second);
            if (const auto* cols = p.second.find("collections")) {
                require(cols->isArray() && cols->arr.size() <= 8);
                for (const auto& col : cols->arr) {
                    require(col.isString() && plain(col.str) && col.str.rfind("plugin_" + p.first + "_", 0) == 0 && col.str.find_first_of(".$/\\") == std::string::npos && b.collections.insert(col.str).second);
                }
            }
            next.plugins.emplace(p.first, std::move(b));
        }
        config_ = std::move(next); packages_.clear(); connections_.clear(); used_ = 0; state_dir_validated_ = false;
        error.clear(); return true;
    } catch (const TlsConfigError& e) { error = e.what(); return false; }
      catch (...) { error = "plugin database config invalid (no live policy changed)"; return false; }
}
bool DatabaseService::start(std::string& error) {
    std::lock_guard<std::mutex> control(control_mutex_);
    AdminLease admin(*this);
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) { error.clear(); return true; }
    if (!config_.enabled) { error = "plugin database module disabled"; return false; }
    if (!state_dir_validated_) { error = "database state directory validation required"; return false; }
    // No native connection or credential lookup until probe/initialize/execute.
    try {
        std::lock_guard<std::mutex> maintenance(maintenance_mutex_);
        maintenance_stop_ = false;
        maintenance_thread_ = std::thread(&DatabaseService::maintenanceLoop, this);
    } catch (...) {
        std::lock_guard<std::mutex> maintenance(maintenance_mutex_);
        maintenance_stop_ = true;
        error = "database maintenance thread unavailable"; return false;
    }
    running_ = true; error.clear(); return true;
}
void DatabaseService::stop() {
    std::lock_guard<std::mutex> control(control_mutex_);
    // Join BEFORE AdminLease: never hold administrative exclusion while waiting
    // for the worker's execution lease to drain. No detach, including destructor.
    joinMaintenance();
    AdminLease admin(*this);
    std::map<std::string, std::shared_ptr<Session>> retired;
    {
        std::lock_guard<std::mutex> pool(pool_mutex_);
        std::lock_guard<std::mutex> lock(mutex_);
        retired.swap(connections_); used_ = 0; running_ = false;
    }
    // Native close may perform IO; no service/pool mutex spans destruction.
}
void DatabaseService::clear() {
    std::lock_guard<std::mutex> control(control_mutex_);
    joinMaintenance();
    AdminLease admin(*this);
    std::map<std::string, std::shared_ptr<Session>> retired;
    {
        std::lock_guard<std::mutex> pool(pool_mutex_);
        std::lock_guard<std::mutex> lock(mutex_);
        retired.swap(connections_); used_ = 0; packages_.clear();
        config_ = ServiceConfig{}; running_ = false; state_dir_validated_ = false;
    }
}
bool DatabaseService::enabled() const { std::lock_guard<std::mutex> lock(mutex_); return running_; }
bool DatabaseService::authorized(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_); return running_ && packages_.count(id);
}
bool DatabaseService::validateStateDirectory(const std::string& package_root, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_); state_dir_validated_ = false;
    try {
        require(fs::path(package_root).is_absolute() && fs::path(config_.state_dir).is_absolute());
        const auto state = fs::weakly_canonical(config_.state_dir), packages = fs::weakly_canonical(package_root);
        require(!within(state, packages));
        for (auto p = fs::path(config_.state_dir); !p.empty();) {
            require(!fs::is_symlink(fs::symlink_status(p)));
            auto parent = p.parent_path(); if (p == parent) break; p = parent;
        }
        state_dir_validated_ = true; error.clear(); return true;
    } catch (...) { error = "database state directory rejected"; return false; }
}
bool DatabaseService::bindPackage(const std::string& id, const std::string& manifest_raw, std::string& error) {
    AdminLease admin(*this);
    std::lock_guard<std::mutex> pool(pool_mutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    try {
        require(config_.enabled && idValid(id) && config_.plugins.count(id));
        const auto manifest = parse(manifest_raw); Binding b = config_.plugins.at(id);
        require(manifest.isObject());
        if (const auto* mid = manifest.find("id")) require(mid->isString() && mid->str == id);
        if (const auto* db = manifest.find("database")) {
            keys(*db, {"required", "type"}); const auto* required = db->find("required");
            require(required && required->type == Value::Type::Bool);
            const auto type = text(*db, "type"); backend(type);
            if (b.source.empty()) { require(config_.defaults.count(type)); b.source = config_.defaults.at(type); }
            require(backendName(config_.sources.at(b.source).endpoint.backend) == type);
        } else {
            // Legacy packages require an explicit source binding, not a default grant.
            require(!b.source.empty());
        }
        const bool mongo = config_.sources.at(b.source).endpoint.backend == MongoDB;
        const std::set<std::string> allowed = mongo ? std::set<std::string>{"find", "insert", "update", "delete"} : std::set<std::string>{"query", "execute", "begin", "commit", "rollback"};
        for (const auto& op : b.operations) require(allowed.count(op));
        require(mongo || b.collections.empty());
        Package package; package.binding = std::move(b); package.manifest = ryjson::dump(manifest);
        package.status.state = "bound"; package.status.version = text(manifest, "version");
        if (connections_.count(id)) dropConnection(*connections_.at(id));
        connections_.erase(id); packages_[id] = std::move(package); error.clear(); return true;
    } catch (...) {
        // A failed rebind revokes any previous initialized authorization.
        if (connections_.count(id)) dropConnection(*connections_.at(id));
        connections_.erase(id); packages_.erase(id); error = "package database binding rejected"; return false;
    }
}
bool DatabaseService::credentials(const std::string& name, const std::string& id, bool admin, ConnectionConfig& out) const {
    const auto found = config_.sources.find(name); if (found == config_.sources.end()) return false;
    const auto& source = found->second; out = source.endpoint; out.database = expand(out.database, id);
    if (out.backend == SQLite) { out.user.clear(); out.password.clear(); return true; }
    out.user = admin ? source.admin_user : expand(source.user, id);
    const auto& env = admin ? source.admin_password_env : source.password_env;
    if (out.user.empty() || env.empty()) return false;
    const char* password = std::getenv(env.c_str()); if (!password || !*password) return false;
    out.password = password; return true;
}
bool DatabaseService::initializePackage(const std::string& id, const std::string& schema_raw, const std::string& manifest_raw, std::string& error) {
    AdminLease admin(*this);
    std::lock_guard<std::mutex> pool(pool_mutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    auto p = packages_.find(id);
    if (p == packages_.end()) { error = "package database binding required"; return false; }
    auto& package = p->second;
    if (connections_.count(id)) dropConnection(*connections_.at(id));
    connections_.erase(id);
    package.status.state = "initializing"; package.status.error.clear(); package.status.completed_steps = 0; package.status.needs_admin = false;
    try {
        require(config_.enabled && state_dir_validated_);
        require(ryjson::dump(parse(manifest_raw)) == package.manifest);
        // Empty/missing schema is never an initialization bypass, including required databases.
        parse(schema_raw);
        ProvisionConfig provision_config;
        provision_config.plugin_id = id; provision_config.schema_json = schema_raw;
        provision_config.manifest_json = manifest_raw; provision_config.state_dir = config_.state_dir;
        require(credentials(package.binding.source, id, false, provision_config.runtime));
        // An absent admin credential is passed as empty for provisioner's needs_admin decision.
        provision_config.admin = config_.sources.at(package.binding.source).endpoint;
        if (!credentials(package.binding.source, id, true, provision_config.admin)) {
            provision_config.admin.user.clear(); provision_config.admin.password.clear();
        }
        // Provisioners may own admin and runtime connections simultaneously.
        // Quiesced administrative path reserves both against the same hard cap.
        require(reserveConnection({}, 2));
        ReservedSlots slots{used_, 2};
        const auto result = provision(provision_config);
        package.status.needs_admin = result.needs_admin;
        package.status.completed_steps = result.completed_steps;
        if (!result.ok) {
            package.status.state = "failed";
            package.status.error = result.needs_admin ? "database initialization requires administrator preconfiguration or review" :
                                                       "database initialization failed; inspect installation journal";
            // provisioner 的具体原因只进 status.error（管理员可见），不回传给插件侧。
            if (!result.error.empty()) package.status.error += " [" + result.error + "]";
            error = package.status.error; return false;
        }
        package.status.state = "initialized"; error.clear(); return true;
    } catch (...) {
        package.status.state = "failed"; package.status.error = "database initialization failed";
        error = package.status.error; return false;
    }
}
std::optional<InstallationStatus> DatabaseService::status(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_); const auto p = packages_.find(id);
    return p == packages_.end() ? std::optional<InstallationStatus>{} : p->second.status;
}
std::string DatabaseService::safeConfigJson() const {
    std::lock_guard<std::mutex> lock(mutex_); Value v = Value::makeObject();
    v.set("enabled", Value::makeBool(config_.enabled)); Value sources = Value::makeObject();
    for (const auto& p : config_.sources) { Value s = Value::makeObject(); s.set("type", Value::makeString(backendName(p.second.endpoint.backend))); sources.set(p.first, std::move(s)); }
    v.set("sources", std::move(sources)); Value plugins = Value::makeObject();
    for (const auto& p : config_.plugins) { Value b = Value::makeObject(); b.set("source", Value::makeString(p.second.source)); plugins.set(p.first, std::move(b)); }
    v.set("plugins", std::move(plugins)); return ryjson::dump(v);
}
std::string DatabaseService::sourcesJson() const {
    std::lock_guard<std::mutex> lock(mutex_); Value sources = Value::makeObject();
    for (const auto& p : config_.sources) {
        Value s = Value::makeObject(); s.set("type", Value::makeString(backendName(p.second.endpoint.backend)));
        sources.set(p.first, std::move(s));
    }
    return ryjson::dump(sources);
}
std::string DatabaseService::statusJson(const std::string& id) const { return safeStatusJson(id); }
std::string DatabaseService::safeStatusJson(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_); auto p = packages_.find(id);
    return p == packages_.end() ? "null" : ryjson::dump(statusValue(p->second.status));
}
bool DatabaseService::probeSource(const std::string& name, std::string& error) {
    AdminLease admin(*this);
    std::lock_guard<std::mutex> pool(pool_mutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    try {
        ConnectionConfig c{};
        // Diagnostic uses runtime identity only. Template sources use a valid reserved probe id.
        require(config_.enabled && credentials(name, "probe", false, c));
        require(reserveConnection({}));
        ReservedSlots slots{used_, 1};
        c.timeout_ms = 5000;
        std::string native_error; auto connection = connect(c, native_error);
        if (!connection) { error = "source runtime connection failed"; return false; }
        error.clear(); return true;
    } catch (...) { error = "source runtime connection failed"; return false; }
}
Result DatabaseService::execute(const std::string& id, const Request& request, bool read_only) {
    ExecutionLease execution(*this);
    std::shared_ptr<Session> session;
    Binding binding;
    Backend type;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = packages_.find(id);
        if (!running_ || found == packages_.end()) return denied("plugin not bound to a database");
        if (found->second.status.state != "initialized") return denied("plugin database not initialized");
        binding = found->second.binding;
        type = config_.sources.at(binding.source).endpoint.backend;
    }
    if (!binding.operations.count(request.op)) return denied("operation not authorized");
    if (read_only && request.op != "query" && request.op != "find" && request.op != "commit" && request.op != "rollback") return denied("read-only isolation tier", 5104);
    if (type == MongoDB) {
        if (!binding.collections.count(request.collection)) return denied("collection not authorized");
    } else if (request.op == "query" || request.op == "execute") {
        auto verdict = request.op == "query" ? dbguard::checkQuery(request.statement, id, false) : dbguard::checkExecute(request.statement, id, false);
        if (!verdict.ok) return denied("SQL rejected by plugin boundary", verdict.err_code);
    }
    {
        std::lock_guard<std::mutex> pool(pool_mutex_);
        auto entry = connections_.find(id);
        if (entry == connections_.end())
            entry = connections_.emplace(id, std::make_shared<Session>()).first;
        session = entry->second;
    }
    // A plugin can have only one gate entrant. Its other callers wait here,
    // never taking additional global FIFO queue positions.
    auto turn = session->sequence.acquire();
    if (!turn) return denied("plugin database queue full or timed out", 5201);
    std::unique_lock<std::timed_mutex> exclusive(session->mutex, std::defer_lock);
    if (!exclusive.try_lock_for(std::chrono::seconds(3))) return denied("plugin database busy", 5201);
    auto permit = gate_.acquire();
    if (!permit) return denied("database admission timeout or queue full", 5201);
    try {
        expireTransaction(*session, std::chrono::steady_clock::now());
        if (session->tx_expired && request.op != "begin")
            return denied("explicit transaction expired; connection closed; start a new transaction", 5201);
        if (!session->connection) {
            ConnectionConfig c{};
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!credentials(binding.source, id, false, c)) return denied("plugin credential unavailable", 5201);
            }
            c.plugin_id = id; c.timeout_ms = 5000;
            {
                std::lock_guard<std::mutex> pool(pool_mutex_);
                if (!reserveConnection(session)) return denied("database connection limit reached", 5201);
            }
            // Reservation counts in-flight connect as used. No service/pool
            // mutex spans connect or execute. Session remains exclusively held.
            try {
                std::string error; session->connection = connect(c, error);
            } catch (...) {
                std::lock_guard<std::mutex> pool(pool_mutex_); --used_; throw;
            }
            if (!session->connection) {
                std::lock_guard<std::mutex> pool(pool_mutex_); --used_;
                return denied("native database unavailable", 5201);
            }
        }
        if (request.op == "begin" && session->in_tx) return denied("transaction already active");
        if ((request.op == "commit" || request.op == "rollback") && !session->in_tx)
            return denied("no explicit transaction active");
        auto result = session->connection->execute(request);
        if (result.ok) {
            if (request.op == "begin") {
                session->in_tx = true; session->tx_expired = false;
                session->tx_started = std::chrono::steady_clock::now();
            } else if (request.op == "commit" || request.op == "rollback") session->in_tx = false;
        } else {
            // Preserve driver certainty; other backends conservatively treat
            // failures during writes/transactions as potentially applied.
            if (request.op != "query" && request.op != "find") result.uncertain = true;
            result.error = result.uncertain ? "native database outcome uncertain; do not retry automatically" :
                                              "native database operation failed";
            result.json = "{}";
            std::lock_guard<std::mutex> pool(pool_mutex_); dropConnection(*session);
        }
        return result;
    } catch (...) {
        std::lock_guard<std::mutex> pool(pool_mutex_); dropConnection(*session);
        auto result = denied("native database unavailable; outcome may be uncertain", 5201);
        result.uncertain = true;
        return result;
    }
}
} // namespace plugindb
