// ============================================================================
// db_proxy.cc — 宿主侧从库代理实现（契约 Z12-Z32）
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "db_proxy.h"
#include "../database/database_service.h"

#include "audit_log.h"
#include "metrics.h"
#include "../common/schema_plan.h"
#include "../common/database_backend.h"
#include "../common/hmac.h"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <memory>
#include <openssl/sha.h>

#include "../common/db_guard.h"
#include "../common/db_proto.h"
#include "../common/json.h"
#include "../common/netutil.h"

#ifdef RUOYI_HAVE_LIBPQ
#include <libpq-fe.h>
#endif

namespace supervisor {
namespace {

#ifdef RUOYI_HAVE_LIBPQ
using PQC = PGconn;

std::string jstr(const char* s) {
    return s ? s : "";
}

// §6 握手校验：库名/role/search_path 不符 → 5204（P0）
bool handshakeOk(PQC* c, const std::string& plugin_id, std::string& why) {
    PGresult* r = PQexec(c, "SELECT current_database(), session_user");
    if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK ||
        PQntuples(r) < 1) {
        why = "handshake query failed";
        if (r) PQclear(r);
        return false;
    }
    std::string db = jstr(PQgetvalue(r, 0, 0));
    std::string usr = jstr(PQgetvalue(r, 0, 1));
    PQclear(r);
    std::string want_role = "plugin_" + plugin_id;
    if (db != "ruoyi_plugin") { why = "database=" + db; return false; }
    if (usr != want_role) { why = "session_user=" + usr; return false; }
    // Z32：search_path = plugin_{id}, pg_catalog（public 不在内）
    std::string quoted_role = "\"";
    for (char ch : want_role) { if (ch == '"') quoted_role += '"'; quoted_role += ch; }
    quoted_role += '"';
    const std::string sp = "SET search_path = " + quoted_role + ", pg_catalog";
    r = PQexec(c, sp.c_str());
    const bool path_ok = r && PQresultStatus(r) == PGRES_COMMAND_OK;
    if (r) PQclear(r);
    if (!path_ok) { why = "cannot set plugin search_path"; return false; }
    const char* args[] = {plugin_id.c_str()};
    r = PQexecParams(c, "SELECT pg_catalog.set_config('app.plugin_id',$1,false)",
                     1, nullptr, args, nullptr, nullptr, 0);
    const bool identity_ok = r && PQresultStatus(r) == PGRES_TUPLES_OK;
    if (r) PQclear(r);
    if (!identity_ok) { why = "cannot bind plugin session identity"; return false; }
    r = PQexec(c, "SELECT rolsuper,rolbypassrls,rolcreatedb,rolcreaterole FROM pg_catalog.pg_roles WHERE rolname=session_user");
    bool role_ok = r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) == 1;
    if (role_ok) for (int i = 0; i < 4; ++i)
        if (std::string(PQgetvalue(r,0,i)) != "f") role_ok = false;
    if (r) PQclear(r);
    if (!role_ok) { why = "plugin role has prohibited attributes"; return false; }
    return true;
}

PQC* connectOne(const DbConfig& cfg, const std::string& plugin_id,
                std::string& err) {
    const std::string port = std::to_string(cfg.port);
    const std::string user = "plugin_" + plugin_id;
    const char* keys[] = {"host", "port", "dbname", "user", "password", "connect_timeout", "options", nullptr};
    const char* values[] = {cfg.host.c_str(), port.c_str(), cfg.dbname.c_str(), user.c_str(),
        cfg.password.c_str(), "3", "-c statement_timeout=5000 -c lock_timeout=3000 -c idle_in_transaction_session_timeout=10000", nullptr};
    PQC* c = PQconnectdbParams(keys, values, 0);
    if (PQstatus(c) != CONNECTION_OK) {
        err = "5201 plugin database connection failed";
        PQfinish(c);
        return nullptr;
    }
    std::string why;
    if (!handshakeOk(c, plugin_id, why)) {
        err = "5204 handshake identity mismatch: " + why;
        PQfinish(c);
        return nullptr;
    }
    return c;
}
#endif  // RUOYI_HAVE_LIBPQ

ryjson::Value errResp(int id, int code, const std::string& msg) {
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("ok", ryjson::Value::makeBool(false));
    v.set("id", ryjson::Value::makeNumber(id));
    v.set("code", ryjson::Value::makeNumber(code));
    v.set("msg", ryjson::Value::makeString(msg));
    return v;
}

// J04/L02：sql_digest —— 字符串/数字字面量掩码后 FNV-1a，
// 保证审计里不出现参数值（C27② 断言 grep 不到 '闸机01'）
std::string sqlDigest(const std::string& sql) {
    std::string m;
    m.reserve(sql.size());
    bool in_str = false;
    char qc = 0;
    for (size_t i = 0; i < sql.size(); ++i) {
        char ch = sql[i];
        if (in_str) {
            if (ch == qc) in_str = false;
            m += '#';
            continue;
        }
        if (ch == '\'' || ch == '"') { in_str = true; qc = ch; m += '#'; continue; }
        if ((ch >= '0' && ch <= '9') ||
            (ch == '.' && i + 1 < sql.size() && sql[i + 1] >= '0' &&
             sql[i + 1] <= '9')) {
            m += '#';
            continue;
        }
        m += ch;
    }
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : m) { h ^= c; h *= 1099511628211ULL; }
    char b[17];
    std::snprintf(b, sizeof(b), "%016llx", (unsigned long long)h);
    return b;
}

}  // namespace

DbProxy::DbProxy(DbConfig cfg) : cfg_(std::move(cfg)) {}
DbProxy::~DbProxy() { stop(); }

void DbProxy::addClient(int fd, const std::string& plugin_id, int pool_size,
                        int qps_limit) {
    std::lock_guard<std::mutex> lk(mu_);
    setPluginTier(plugin_id, 0); // every generation starts unverified
    Client c;
    c.fd = fd;
    c.plugin_id = plugin_id;
    c.pool_size = pool_size > 0 ? (pool_size > 2 ? 2 : pool_size) : 1;
    c.qps_limit = qps_limit > 0 ? qps_limit : 0;
#ifdef RUOYI_HAVE_LIBPQ
    c.conns.assign(c.pool_size, nullptr);
    c.conn_busy.assign(c.pool_size, false);
#endif
    clients_[plugin_id] = std::move(c);
}

void DbProxy::setPluginTier(const std::string& plugin_id, int tier) {
    std::lock_guard<std::mutex> lock(tier_mu_);
    plugin_tiers_[plugin_id] = tier >= 1 && tier <= 4 ? tier : 0;
}

void DbProxy::removeClient(const std::string& plugin_id) {
    auditWrite(plugin_id, "", "DBPROXY:removeClient", "", 0, 0);
    std::lock_guard<std::mutex> lk(mu_);
    auto it = clients_.find(plugin_id);
    if (it == clients_.end()) return;
    if (it->second.fd >= 0) ::close(it->second.fd);
#ifdef RUOYI_HAVE_LIBPQ
    for (void* p : it->second.conns)
        if (p) PQfinish(static_cast<PQC*>(p));
#endif
    clients_.erase(it);
}

void DbProxy::start() {
    if (run_.exchange(true)) return;
    th_ = std::thread([this] { loop(); });
}

void DbProxy::stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& kv : clients_) {
        if (kv.second.fd >= 0) ::close(kv.second.fd);
#ifdef RUOYI_HAVE_LIBPQ
        for (void* p : kv.second.conns)
            if (p) PQfinish(static_cast<PQC*>(p));
#endif
    }
    clients_.clear();
}

long DbProxy::queryCount(const std::string& plugin_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = query_counts_.find(plugin_id);
    return it == query_counts_.end() ? 0 : it->second;
}

PoolStat DbProxy::poolStat(const std::string& plugin_id) {
    PoolStat st;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = clients_.find(plugin_id);
    if (it == clients_.end()) return st;
#ifdef RUOYI_HAVE_LIBPQ
    st.size = static_cast<int>(it->second.conns.size());
    for (bool b : it->second.conn_busy)
        if (b) ++st.inuse;
#endif
    return st;
}

std::pair<int, int> DbProxy::globalPool() {
    if (database_service_) {
        ryjson::Value stats;
        if (ryjson::parse(database_service_->poolStats(), stats) && stats.isObject()) {
            auto* used = stats.find("used"); auto* maximum = stats.find("max");
            if (used && maximum) return {used->getInt(0), maximum->getInt(30)};
        }
        return {0, 30};
    }
    std::lock_guard<std::mutex> lk(mu_);
    int used = 0;
    for (auto& kv : clients_)
        for (void* p : kv.second.conns)
            if (p) ++used;
    return {used, kGlobalPoolMax};
}

bool DbProxy::applyPackageSchema(const std::string& plugin_id,
                                  const std::string& schema_json,
                                  const std::string& manifest_json, std::string& err) {
    if (!requireImplementedBackend(cfg_.backend, err)) return false;
    SchemaPlan plan;
    if (!compileSchema(schema_json, manifest_json, plugin_id, "plugin_" + plugin_id, plan, err)) return false;
#ifndef RUOYI_HAVE_LIBPQ
    err = "5201 schema installation requires libpq"; return false;
#else
    if (cfg_.dbname != "ruoyi_plugin" || cfg_.admin_user.empty()) {
        err = "5204 explicit plugin database admin configuration required"; return false;
    }
    const std::string port = std::to_string(cfg_.port);
    const char* keys[] = {"host", "port", "dbname", "user", "password", "connect_timeout", "options", nullptr};
    const char* values[] = {cfg_.host.c_str(), port.c_str(), cfg_.dbname.c_str(), cfg_.admin_user.c_str(),
        cfg_.admin_password.c_str(), "3", "-c statement_timeout=5000 -c lock_timeout=3000", nullptr};
    std::unique_ptr<PGconn, decltype(&PQfinish)> conn(PQconnectdbParams(keys, values, 0), PQfinish);
    if (!conn || PQstatus(conn.get()) != CONNECTION_OK) { err = "5201 schema admin connection failed"; return false; }
    auto command = [&](const std::string& sql) {
        std::unique_ptr<PGresult, decltype(&PQclear)> r(PQexec(conn.get(), sql.c_str()), PQclear);
        return r && PQresultStatus(r.get()) == PGRES_COMMAND_OK;
    };
    auto params = [&](const char* sql, const std::vector<std::string>& args) {
        std::vector<const char*> pointers; for (const auto& arg : args) pointers.push_back(arg.c_str());
        return PQexecParams(conn.get(), sql, static_cast<int>(pointers.size()), nullptr,
                            pointers.data(), nullptr, nullptr, 0);
    };
    std::unique_ptr<PGresult, decltype(&PQclear)> identity(
        PQexec(conn.get(), "SELECT current_database()"), PQclear);
    if (!identity || PQresultStatus(identity.get()) != PGRES_TUPLES_OK || PQntuples(identity.get()) != 1 ||
        std::string(PQgetvalue(identity.get(), 0, 0)) != "ruoyi_plugin") {
        err = "5204 schema database identity mismatch"; return false;
    }
    if (!command("SET search_path = pg_catalog")) { err = "5201 cannot secure schema search_path"; return false; }
    std::unique_ptr<PGresult, decltype(&PQclear)> role(params(
        "SELECT rolsuper,rolbypassrls,rolcreatedb,rolcreaterole FROM pg_catalog.pg_roles WHERE rolname=$1",
        {"plugin_" + plugin_id}), PQclear);
    if (!role || PQresultStatus(role.get()) != PGRES_TUPLES_OK || PQntuples(role.get()) != 1)
        { err = "5204 dedicated plugin role must be provisioned before installation"; return false; }
    for (int col = 0; col < 4; ++col)
        if (std::string(PQgetvalue(role.get(),0,col)) != "f")
            { err = "5204 plugin role has prohibited administrative attributes"; return false; }
    if (!command("BEGIN")) { err = "5201 schema transaction failed"; return false; }
    auto fail = [&](const char* message) { command("ROLLBACK"); err = message; return false; };
    std::unique_ptr<PGresult, decltype(&PQclear)> lock(params(
        "SELECT pg_advisory_xact_lock(hashtextextended($1,0))", {"ruoyi-schema-install:" + plugin_id}), PQclear);
    if (!lock || PQresultStatus(lock.get()) != PGRES_TUPLES_OK) return fail("5201 schema installation lock failed");
    // Registry is host-owned: never grant access or DDL rights to plugin roles.
    if (!command("CREATE SCHEMA IF NOT EXISTS ruoyi_host_meta") ||
        !command("REVOKE ALL ON SCHEMA ruoyi_host_meta FROM PUBLIC") ||
        !command("CREATE TABLE IF NOT EXISTS ruoyi_host_meta.plugin_schema_registry (plugin_id text PRIMARY KEY, version text NOT NULL, digest text NOT NULL)"))
        return fail("5201 schema registry unavailable");
    unsigned char schema_digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(schema_json.data()), schema_json.size(), schema_digest);
    const std::string digest = rycrypto::hexEncode(std::string(reinterpret_cast<char*>(schema_digest), sizeof(schema_digest)));
    std::unique_ptr<PGresult, decltype(&PQclear)> installed(params(
        "SELECT version,digest FROM ruoyi_host_meta.plugin_schema_registry WHERE plugin_id=$1 FOR UPDATE", {plugin_id}), PQclear);
    if (!installed || PQresultStatus(installed.get()) != PGRES_TUPLES_OK) return fail("5201 schema registry lookup failed");
    if (PQntuples(installed.get()) > 0) {
        if (std::string(PQgetvalue(installed.get(),0,0)) != plan.version ||
            std::string(PQgetvalue(installed.get(),0,1)) != digest)
            return fail("5103 installed schema changed; manual migration approval required");
        if (!command("COMMIT")) return fail("5201 schema commit outcome unknown");
        err.clear(); return true;
    }
    const std::string dbschema = "\"plugin_" + plugin_id + "\"";
    if (!command("CREATE SCHEMA IF NOT EXISTS " + dbschema) ||
        !command("REVOKE ALL ON SCHEMA " + dbschema + " FROM PUBLIC") ||
        !command("GRANT USAGE ON SCHEMA " + dbschema + " TO " + dbschema))
        return fail("5201 plugin schema creation failed");
    for (const auto& statement : plan.statements)
        if (!command(statement)) return fail("5103 schema application failed; transaction rolled back");
    std::unique_ptr<PGresult, decltype(&PQclear)> saved(params(
        "INSERT INTO ruoyi_host_meta.plugin_schema_registry(plugin_id,version,digest) VALUES($1,$2,$3)",
        {plugin_id, plan.version, digest}), PQclear);
    if (!saved || PQresultStatus(saved.get()) != PGRES_COMMAND_OK) return fail("5201 schema registry update failed");
    if (!command("COMMIT")) return fail("5201 schema commit outcome unknown");
    auditWrite(plugin_id, "", "SCHEMA_APPLY", digest, 200, 0);
    err.clear(); return true;
#endif
}

bool DbProxy::shadowApply(const std::string& plugin_id,
                          const std::string& ddl, std::string& err) {
    if (!requireImplementedBackend(cfg_.backend, err)) return false;
#ifndef RUOYI_HAVE_LIBPQ
    err = "libpq not available";
    return false;
#else
    // 管理员连接（建 schema 需要高权限；插件 role 只有自己 schema 的权）
    std::string user = cfg_.admin_user.empty() ? "postgres" : cfg_.admin_user;
    std::string pw = cfg_.admin_password.empty() ? cfg_.password
                                                 : cfg_.admin_password;
    std::string ci = "host=" + cfg_.host + " port=" + std::to_string(cfg_.port) +
                     " dbname=" + cfg_.dbname + " user=" + user +
                     " password=" + pw + " connect_timeout=5";
    PQC* c = PQconnectdb(ci.c_str());
    explicit_bzero(ci.data(), ci.size());
    if (PQstatus(c) != CONNECTION_OK) {
        err = std::string("shadow connect: ") + PQerrorMessage(c);
        PQfinish(c);
        return false;
    }
    std::string schema = "plugin_" + plugin_id + "_dryrun";
    auto exec = [&](const std::string& sql) -> bool {
        PGresult* r = PQexec(c, sql.c_str());
        bool ok = r && PQresultStatus(r) == PGRES_COMMAND_OK;
        if (!ok && r == nullptr) ok = false;
        if (r) {
            if (PQresultStatus(r) == PGRES_FATAL_ERROR) {
                err = PQerrorMessage(c);
            }
            PQclear(r);
        }
        return ok;
    };
    bool ok = exec("DROP SCHEMA IF EXISTS " + schema + " CASCADE") &&
              exec("CREATE SCHEMA " + schema);
    if (ok) {
        // ddl 按 ';' 切分逐条执行，表名替换 plugin_{id}_ → schema. 前缀
        size_t pos = 0;
        while (ok && pos <= ddl.size()) {
            size_t semi = ddl.find(';', pos);
            std::string stmt = ddl.substr(
                pos, semi == std::string::npos ? std::string::npos
                                               : semi - pos);
            pos = (semi == std::string::npos) ? ddl.size() + 1 : semi + 1;
            // 去首尾空白；空语句跳过
            size_t b = stmt.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) continue;
            stmt = stmt.substr(b);
            // 表名限定到 dryrun schema：plugin_{id}_xxx → schema.plugin_{id}_xxx
            std::string tprefix = "plugin_" + plugin_id + "_";
            size_t tp = stmt.find(tprefix);
            if (tp != std::string::npos) {
                stmt.insert(tp, schema + ".");
            }
            ok = exec(stmt);
        }
    }
    // 无论成败都清理影子 schema（试跑不留痕）
    exec("DROP SCHEMA IF EXISTS " + schema + " CASCADE");
    PQfinish(c);
    return ok;
#endif
}

// Z26/Z30：全局连接总数（跨插件），上限 kGlobalPoolMax=30
int DbProxy::totalConnsLocked() const {
    int n = 0;
    for (const auto& kv : clients_)
        for (void* p : kv.second.conns)
            if (p) ++n;
    return n;
}

void DbProxy::loop() {
    while (run_) {
        std::vector<pollfd> pfds;
        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& kv : clients_) {
                if (kv.second.fd >= 0) {
                    pfds.push_back({kv.second.fd, POLLIN, 0});
                    ids.push_back(kv.first);
                }
            }
        }
        if (pfds.empty()) {
            struct timespec ts = {0, 200 * 1000 * 1000};
            nanosleep(&ts, nullptr);
            continue;
        }
        int n = ::poll(pfds.data(), pfds.size(), 200);
        if (n <= 0) continue;
        for (size_t i = 0; i < pfds.size(); ++i) {
            if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            Client* c = nullptr;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = clients_.find(ids[i]);
                if (it != clients_.end()) c = &it->second;
            }
            if (c == nullptr) continue;
            if (pfds[i].revents & (POLLHUP | POLLERR)) {
                auditWrite(ids[i], "", "DBPROXY:poll",
                           "revents=" + std::to_string(pfds[i].revents), 0, 0);
            }
            if (pfds[i].revents & (POLLHUP | POLLERR) &&
                !(pfds[i].revents & POLLIN)) {
                removeClient(c->plugin_id);
                continue;
            }
            serveOne(*c);
        }

        // FT-TX-05/Z07：idle-in-tx 主动清扫 —— 事务持有 >10s 强制
        // ROLLBACK（不等下一次请求才发现），连接归还池
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto now = std::chrono::steady_clock::now();
            for (auto& kv : clients_) {
                Client& cc = kv.second;
                if (!cc.in_txn || cc.txn_conn == nullptr) continue;
                if (now - cc.txn_start <= std::chrono::seconds(10)) continue;
                PQexec(static_cast<PQC*>(cc.txn_conn), "ROLLBACK");
                PQC* tc = static_cast<PQC*>(cc.txn_conn);
                cc.in_txn = false;
                cc.txn_conn = nullptr;
                for (size_t i = 0; i < cc.conns.size(); ++i)
                    if (cc.conns[i] == tc) cc.conn_busy[i] = false;
            }
        }
    }
}

void DbProxy::serveOne(Client& c) {
    char buf[16384];
    ssize_t n = ::recv(c.fd, buf, sizeof(buf), 0);
    if (n <= 0) {
        auditWrite(c.plugin_id, "", "DBPROXY:recv",
                   "n=" + std::to_string(n) + " errno=" + std::to_string(errno), 0, 0);
        removeClient(c.plugin_id);
        return;
    }
    c.rbuf.append(buf, static_cast<size_t>(n));
    std::string frame;
    while (dbproto::takeFrame(c.rbuf, frame)) {
        std::string resp = handleRequest(c, frame);
        // J04/L02 + Q14：每请求审计（sql_digest 无字面量）+
        // plugin_db_denied_total{code} 三分桶指标（5xxx 段独立）
        {
            ryjson::Value rq;
            if (ryjson::parse(frame, rq) && rq.isObject()) {
                auto* opv = rq.find("op");
                auto* sqlv = rq.find("sql");
                std::string op = opv ? opv->getString() : "";
                std::string sql = sqlv ? sqlv->getString() : "";
                int code = 0;
                size_t cp = resp.find("\"code\":");
                if (cp != std::string::npos)
                    code = std::atoi(resp.c_str() + cp + 7);
                // 只有真拒绝（ok:false）才计 denied——truncated 的
                // 5202 是成功响应的截断标记，不算拒绝
                bool denied = resp.find("\"ok\":false") != std::string::npos;
                if (code > 0 && denied) {
                    Metrics::instance().incCounter(
                        "plugin_db_denied_total",
                        "{plugin_id=\"" + c.plugin_id +
                            "\",code=\"" + std::to_string(code) + "\"}");
                }
                auditWrite(c.plugin_id, "", "DB:" + op,
                           sql.empty() ? op : sqlDigest(sql), code, 0,
                           (op == "query" || op == "execute") ? 1 : 0);
            }
        }
        if (!resp.empty()) {
            std::string pkt = dbproto::encodeFrame(resp);
            // DEBUG: 逐 send 捕获 errno（writeFully 内部 errno 可能被覆写）
            size_t off = 0; int serr = 0; ssize_t sw = 0;
            while (off < pkt.size()) {
                sw = ::send(c.fd, pkt.data() + off, pkt.size() - off, MSG_NOSIGNAL);
                if (sw < 0) { if (errno == EINTR) continue; serr = errno; break; }
                off += static_cast<size_t>(sw);
            }
            if (sw < 0 || off < pkt.size()) {
                auditWrite(c.plugin_id, "", "DBPROXY:writeFully",
                           "fd=" + std::to_string(c.fd) + " errno=" + std::to_string(serr) +
                               " sent=" + std::to_string(off) + "/" + std::to_string(pkt.size()), 0, 0);
                removeClient(c.plugin_id);
                return;
            }
        }
    }
}

std::string DbProxy::handleRequest(Client& c, const std::string& req_json) {
    ryjson::Value req;
    if (!ryjson::parse(req_json, req) || !req.isObject()) {
        return ryjson::dump(errResp(0, 5102, "bad request frame"));
    }
    int id = req.find("id") ? req.find("id")->getInt(0) : 0;
    std::string op = req.find("op") ? req.find("op")->getString() : "";

    int actual_tier = 0;
    {
        std::lock_guard<std::mutex> lock(tier_mu_);
        auto it = plugin_tiers_.find(c.plugin_id);
        if (it != plugin_tiers_.end()) actual_tier = it->second;
    }
    if (actual_tier == 0)
        return ryjson::dump(errResp(id, 5104, "plugin isolation unverified"));
    const bool read_only = actual_tier <= 2 || tier_.load() <= 2;
    if (database_service_) {
        plugindb::Request request;
        request.op = op;
        if (auto* value = req.find("sql"); value && value->isString()) request.statement = value->str;
        if (auto* value = req.find("params")) {
            if (!value->isArray() || value->arr.size() > 256) return ryjson::dump(errResp(id, 5102, "invalid params"));
            for (const auto& arg : value->arr) {
                if (!arg.isString()) return ryjson::dump(errResp(id, 5102, "invalid parameter type"));
                request.params.push_back(arg.str);
            }
        }
        if (auto* value = req.find("collection"); value && value->isString()) request.collection = value->str;
        if (auto* value = req.find("document")) request.document_json = ryjson::dump(*value);
        auto result = database_service_->execute(c.plugin_id, request, read_only);
        if (!result.ok) {
            auto response = errResp(id, result.code, result.error);
            response.set("uncertain", ryjson::Value::makeBool(result.uncertain));
            return ryjson::dump(response);
        }
        ryjson::Value output;
        if (!ryjson::parse(result.json, output) || !output.isObject()) return ryjson::dump(errResp(id, 5201, "invalid native response"));
        output.set("ok", ryjson::Value::makeBool(true));
        output.set("id", ryjson::Value::makeNumber(id));
        return ryjson::dump(output);
    }
    std::string backend_error;
    if (!requireImplementedBackend(cfg_.backend, backend_error))
        return ryjson::dump(errResp(id, 5204, backend_error));

    // ping：探活（§6 reload 第 5 步 SELECT 1 等价物）
    if (op == "ping") {
        ryjson::Value v = ryjson::Value::makeObject();
        v.set("ok", ryjson::Value::makeBool(true));
        v.set("id", ryjson::Value::makeNumber(id));
        return ryjson::dump(v);
    }

#ifndef RUOYI_HAVE_LIBPQ
    return ryjson::dump(errResp(id, 5201, "libpq not available"));
#else
    // 5104：Tier≤2 降级档只读——写操作（execute/begin）一律拒绝
    if ((op == "execute" || op == "begin") && read_only) {
        return ryjson::dump(errResp(id, 5104, "tier<=2 read-only mode"));
    }
    // ---- 取连接 ----
    // Z26/Z30：全局池 30 打满 → 5201（规范：5201=连不上/超时/池占满；
    // 5202 保留给截断/限流语义，见下方 qps 与 truncated 分支）
    auto getConn = [&]() -> PQC* {
        // 事务中：固定 txn_conn
        if (c.in_txn && c.txn_conn != nullptr) return static_cast<PQC*>(c.txn_conn);
        for (size_t i = 0; i < c.conns.size(); ++i) {
            if (!c.conn_busy[i]) {
                if (c.conns[i] == nullptr) {
                    // 池是保险丝不是水管：全局 30 上限，超限拒绝不扩容
                    if (totalConnsLocked() >= kGlobalPoolMax) return nullptr;
                    std::string cerr;
                    c.conns[i] = connectOne(cfg_, c.plugin_id, cerr);
                    if (c.conns[i] == nullptr) return nullptr;
                }
                c.conn_busy[i] = true;
                return static_cast<PQC*>(c.conns[i]);
            }
        }
        return nullptr;  // 池满（pool≤2 串行代理下不会发生）
    };
    auto putConn = [&](PQC* p) {
        if (c.in_txn && c.txn_conn == p) return;  // 事务连接不还池
        for (size_t i = 0; i < c.conns.size(); ++i) {
            if (c.conns[i] == p) { c.conn_busy[i] = false; return; }
        }
    };

    // ---- Z07 事务超时：>10s 强制 rollback（请求路径懒检查 + loop() 主动清扫）----
    auto txnTimeout = [&]() {
        if (c.in_txn &&
            std::chrono::steady_clock::now() - c.txn_start >
                std::chrono::seconds(10)) {
            PQexec(static_cast<PQC*>(c.txn_conn), "ROLLBACK");
            c.in_txn = false;
            PQC* tc = static_cast<PQC*>(c.txn_conn);
            c.txn_conn = nullptr;
            putConn(tc);  // 归还被强制回滚的事务连接
            return true;
        }
        return false;
    };

    // FT-POOL-01：resources.qps 滑动窗口限流（1s 窗）——
    // 超限 → 5202（规范：5202 = 截断/限流语义）；只计 query/execute
    if ((op == "query" || op == "execute") && c.qps_limit > 0) {
        long long now = std::chrono::duration_cast<
            std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                            .count();
        if (now - c.qps_win_start >= 1000) {
            c.qps_win_start = now;
            c.qps_count = 0;
        }
        if (++c.qps_count > c.qps_limit) {
            return ryjson::dump(errResp(id, 5202, "db qps limit exceeded"));
        }
    }

    PQC* conn = getConn();
    if (conn == nullptr) {
        // 5201 = 连接建立失败 / 全局池 30 打满 / 插件池占满
        // （规范 §8：5202 是截断/限流语义，不用于池耗尽）
        return ryjson::dump(errResp(id, 5201,
                                    "db pool exhausted/unavailable"));
    }

    auto finish = [&](ryjson::Value v) {
        std::string out = ryjson::dump(v);
        putConn(conn);
        return out;
    };

    if (op == "begin") {
        if (c.in_txn) { putConn(conn); return ryjson::dump(errResp(id, 5102, "nested txn")); }
        PGresult* r = PQexec(conn, "BEGIN");
        bool ok = r && PQresultStatus(r) == PGRES_COMMAND_OK;
        if (r) PQclear(r);
        if (!ok) { putConn(conn); return ryjson::dump(errResp(id, 5201, "BEGIN failed")); }
        c.in_txn = true;
        c.txn_conn = conn;
        c.txn_start = std::chrono::steady_clock::now();
        ryjson::Value v = ryjson::Value::makeObject();
        v.set("ok", ryjson::Value::makeBool(true));
        v.set("id", ryjson::Value::makeNumber(id));
        return finish(v);
    }
    if (op == "commit" || op == "rollback") {
        if (!c.in_txn || c.txn_conn != conn) {
            putConn(conn);
            return ryjson::dump(errResp(id, 5102, "no active txn"));
        }
        PGresult* r = PQexec(conn, op == "commit" ? "COMMIT" : "ROLLBACK");
        bool ok = r && PQresultStatus(r) == PGRES_COMMAND_OK;
        if (r) PQclear(r);
        c.in_txn = false;
        PQC* tc = static_cast<PQC*>(c.txn_conn);
        c.txn_conn = nullptr;
        putConn(tc);
        if (!ok) return ryjson::dump(errResp(id, 5201, op + " failed"));
        ryjson::Value v = ryjson::Value::makeObject();
        v.set("ok", ryjson::Value::makeBool(true));
        v.set("id", ryjson::Value::makeNumber(id));
        return finish(v);
    }

    if (txnTimeout()) {
        putConn(conn);
        return ryjson::dump(errResp(id, 5201, "txn held >10s, forced rollback"));
    }

    // ---- query / execute ----
    {
        std::lock_guard<std::mutex> lk(mu_);
        ++query_counts_[c.plugin_id];  // J05 db_queries 审计计数
    }
    auto* sqlv = req.find("sql");
    std::string sql = sqlv ? sqlv->getString() : "";
    // params[] → PQExecParams
    std::vector<const char*> pparams;
    std::vector<std::string> pstore;
    if (auto* pv = req.find("params"); pv != nullptr && pv->isArray()) {
        for (const auto& e : pv->arr) {
            pstore.push_back(e.getString());
            pparams.push_back(pstore.back().c_str());
        }
    }
    pparams.push_back(nullptr);

    int n_params = static_cast<int>(pparams.size()) - 1;
    const char* const* par = n_params > 0 ? pparams.data() : nullptr;

    if (op == "query") {
        // 守卫复检（纵深防御，沙箱侧已查过）
        dbguard::Verdict gv =
            dbguard::checkQuery(sql, c.plugin_id, false);
        if (!gv.ok) {
            putConn(conn);
            return ryjson::dump(errResp(id, gv.err_code, gv.detail));
        }
        auto qstart = std::chrono::steady_clock::now();
        PGresult* r = PQexecParams(conn, sql.c_str(), n_params, nullptr,
                                   par, nullptr, nullptr, 0);
        // J10：慢查询 >1s 计数（告警评估输入）
        double qms = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - qstart)
                         .count();
        if (qms > 1000.0) {
            Metrics::instance().incCounter(
                "plugin_db_slow_queries_total",
                "{plugin_id=\"" + c.plugin_id + "\"}");
        }
        if (r == nullptr ||
            (PQresultStatus(r) != PGRES_TUPLES_OK &&
             PQresultStatus(r) != PGRES_COMMAND_OK)) {
            std::string m = r ? PQerrorMessage(conn) : "exec failed";
            if (r) PQclear(r);
            putConn(conn);
            return ryjson::dump(errResp(id, 5201, m));
        }
        int nrows = PQntuples(r), ncols = PQnfields(r);
        bool trunc = nrows > dbguard::kMaxSelectRows;
        if (trunc) nrows = dbguard::kMaxSelectRows;
        ryjson::Value v = ryjson::Value::makeObject();
        v.set("ok", ryjson::Value::makeBool(true));
        v.set("id", ryjson::Value::makeNumber(id));
        v.set("truncated", ryjson::Value::makeBool(trunc));
        if (trunc) {
            // C27③/8.txt：截断要在 code 段记 5202（插件必须处理
            // truncated 分批查，F18）——ok 仍 true，数据已截到 1000 行
            v.set("code", ryjson::Value::makeNumber(5202));
        }
        ryjson::Value cols = ryjson::Value::makeArray();
        for (int j = 0; j < ncols; ++j)
            cols.arr.push_back(ryjson::Value::makeString(
                PQfname(r, j) ? PQfname(r, j) : ""));
        v.set("cols", cols);
        ryjson::Value rows = ryjson::Value::makeArray();
        for (int i = 0; i < nrows; ++i) {
            ryjson::Value row = ryjson::Value::makeArray();
            for (int j = 0; j < ncols; ++j) {
                char* val = PQgetvalue(r, i, j);
                row.arr.push_back(ryjson::Value::makeString(
                    (val && PQgetisnull(r, i, j) == 0) ? val : ""));
            }
            rows.arr.push_back(row);
        }
        v.set("rows", rows);
        if (r) PQclear(r);
        return finish(v);
    }

    if (op == "execute") {
        dbguard::Verdict gv =
            dbguard::checkExecute(sql, c.plugin_id, false);
        if (!gv.ok) {
            putConn(conn);
            return ryjson::dump(errResp(id, gv.err_code, gv.detail));
        }
        // Z05：非事务态下 >100 行影响 → 包一层隐式事务回滚
        bool wrap = !c.in_txn;
        if (wrap) {
            PGresult* b = PQexec(conn, "BEGIN");
            if (b) PQclear(b);
        }
        auto estart = std::chrono::steady_clock::now();
        PGresult* r = PQexecParams(conn, sql.c_str(), n_params, nullptr,
                                   par, nullptr, nullptr, 0);
        double ems = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - estart)
                         .count();
        if (ems > 1000.0) {
            Metrics::instance().incCounter(
                "plugin_db_slow_queries_total",
                "{plugin_id=\"" + c.plugin_id + "\"}");
        }
        if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
            std::string m = r ? PQerrorMessage(conn) : "exec failed";
            if (r) PQclear(r);
            if (wrap) { PGresult* rb = PQexec(conn, "ROLLBACK"); if (rb) PQclear(rb); }
            putConn(conn);
            return ryjson::dump(errResp(id, 5201, m));
        }
        long affected = std::atol(PQcmdTuples(r));
        PQclear(r);
        bool over = affected > dbguard::kMaxAffectedRows;
        if (wrap) {
            PGresult* e = PQexec(conn, over ? "ROLLBACK" : "COMMIT");
            if (e) PQclear(e);
        } else if (over) {
            // 事务内超限：标记让上层回滚（此处直接 ROLLBACK 整个事务）
            PGresult* rb = PQexec(conn, "ROLLBACK");
            if (rb) PQclear(rb);
            c.in_txn = false;
            PQC* tc = static_cast<PQC*>(c.txn_conn);
            c.txn_conn = nullptr;
            conn = tc;
        }
        ryjson::Value v = ryjson::Value::makeObject();
        v.set("ok", ryjson::Value::makeBool(!over));
        v.set("id", ryjson::Value::makeNumber(id));
        if (over) {
            v.set("code", ryjson::Value::makeNumber(5203));
            v.set("msg", ryjson::Value::makeString(
                "affected " + std::to_string(affected) +
                " > 100, rolled back"));
        } else {
            v.set("affected", ryjson::Value::makeNumber(affected));
        }
        return finish(v);
    }

    putConn(conn);
    return ryjson::dump(errResp(id, 5102, "unknown op: " + op));
#endif  // RUOYI_HAVE_LIBPQ
}

}  // namespace supervisor
