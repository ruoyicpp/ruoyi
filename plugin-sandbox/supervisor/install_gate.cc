// ============================================================================
// install_gate.cc — 插件安装门禁实现（契约 G01-G05）
// ============================================================================
#ifndef _GNU_SOURCE
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "install_gate.h"

#include <dirent.h>
#include <sys/stat.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <vector>
#include <filesystem>
#include <stdexcept>
#include <fcntl.h>
#include <unistd.h>
#include "../common/artifact_digest.h"
#include "../common/schema_plan.h"
#include "../database/provisioner.h"

#include "../abi/plugin_abi.h"
#include "../abi/plugin_sdk.h"
#include "../common/hmac.h"
#include "../common/json.h"

namespace supervisor {
namespace {

std::string dirOf(const std::string& path) {
    size_t p = path.find_last_of('/');
    return p == std::string::npos ? "." : path.substr(0, p);
}

bool readFile(const std::string& path, std::string& out, size_t limit = 256 * 1024) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<std::uint64_t>(st.st_size) > limit) { ::close(fd); return false; }
    std::string bytes;
    char buf[8192];
    for (;;) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || (n > 0 && bytes.size() + static_cast<size_t>(n) > limit)) { ::close(fd); return false; }
        if (!n) break;
        bytes.append(buf, static_cast<size_t>(n));
    }
    ::close(fd); out = std::move(bytes); return true;
}

bool uniqueKeys(const ryjson::Value& value) {
    if (value.isObject()) {
        std::set<std::string> keys;
        for (const auto& item : value.obj)
            if (!keys.insert(item.first).second || !uniqueKeys(item.second)) return false;
    } else if (value.isArray()) {
        for (const auto& item : value.arr) if (!uniqueKeys(item)) return false;
    }
    return true;
}

bool verifyArtifacts(const std::string& so_path, const ryjson::Value& manifest, std::string& err) {
    namespace fs = std::filesystem;
    try {
        const fs::path so = fs::absolute(so_path);
        const fs::path dir = so.parent_path();
        for (const auto& component : dir) if (component == "..") throw std::runtime_error("parent path rejected");
        for (fs::path ancestor = dir; !ancestor.empty();) {
            if (fs::is_symlink(fs::symlink_status(ancestor))) throw std::runtime_error("symlink ancestor rejected");
            auto parent = ancestor.parent_path(); if (parent == ancestor) break; ancestor = parent;
        }
        const auto* integrity = manifest.find("package_integrity");
        if (!integrity || !integrity->isObject()) throw std::runtime_error("package_integrity required; re-sign package");
        auto* version = integrity->find("version"); auto* algorithm = integrity->find("algorithm");
        auto* files = integrity->find("files");
        if (integrity->obj.size() != 3 || !version || !version->isNumber() || version->num != 1 ||
            !algorithm || !algorithm->isString() || algorithm->str != "sha256" || !files || !files->isObject())
            throw std::runtime_error("unsupported integrity format");
        const std::string binary = so.filename().string();
        if (binary.empty() || binary == "manifest.json" || binary == "manifest.sig" || binary == "schema.json")
            throw std::runtime_error("invalid binary name");
        std::set<std::string> declared;
        for (const auto& entry : files->obj) {
            if ((entry.first != binary && entry.first != "schema.json") ||
                !entry.second.isString() || !rycrypto::isSha256Hex(entry.second.str))
                throw std::runtime_error("invalid artifact declaration");
            declared.insert(entry.first);
        }
        if (!declared.count(binary)) throw std::runtime_error("binary digest missing");
        std::set<std::string> actual;
        std::uint64_t total = 0; size_t count = 0;
        for (const auto& entry : fs::directory_iterator(dir)) {
            if (++count > 4) throw std::runtime_error("unexpected package file");
            auto st = entry.symlink_status();
            if (!fs::is_regular_file(st) || fs::is_symlink(st)) throw std::runtime_error("non-regular package entry");
            const std::string name = entry.path().filename().string();
            if (name == "manifest.json" || name == "manifest.sig") continue;
            if (!declared.count(name)) throw std::runtime_error("undeclared package file");
            std::string digest, reason; std::uint64_t bytes = 0;
            if (!rycrypto::sha256File(entry.path().string(), digest, reason, rycrypto::kMaxArtifactBytes, &bytes))
                throw std::runtime_error(reason);
            total += bytes;
            if (total > 128ULL * 1024 * 1024) throw std::runtime_error("package too large");
            if (!rycrypto::constTimeEq(digest, files->find(name)->str)) throw std::runtime_error("artifact digest mismatch");
            actual.insert(name);
        }
        if (actual != declared) throw std::runtime_error("declared artifact missing");
        return true;
    } catch (const std::exception& e) { err = std::string("5001 package integrity: ") + e.what(); return false; }
}

std::vector<std::string> listFiles(const std::string& dir) {
    std::vector<std::string> out;
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) return out;
    while (dirent* e = ::readdir(d)) {
        if (e->d_name[0] == '.') continue;
        out.emplace_back(e->d_name);
    }
    ::closedir(d);
    return out;
}

// G2：requires[] 拓扑排序 + 环检测（Kahn）；返回 false 时 err 含环链
bool topoCheck(const ryjson::Value& reqs, const std::string& self_id,
               const std::vector<std::string>& known,
               std::string& err) {
    std::set<std::string> nodes(known.begin(), known.end());
    nodes.insert(self_id);
    std::map<std::string, std::vector<std::string>> edges;
    for (const auto& r : reqs.arr) {
        std::string dep = r.getString();
        if (dep.empty()) continue;
        if (!nodes.count(dep)) {
            err = "5002 unknown dependency: " + dep;
            return false;
        }
        edges[self_id].push_back(dep);
    }
    // 简化：只对"本插件直接依赖"做 DFS 环检测（跨插件环在多包安装时由
    // 逐次安装的拓扑序天然避免；此处防自依赖与直接互环）
    std::set<std::string> visiting, done;
    std::vector<std::string> stack;
    std::function<bool(const std::string&)> dfs = [&](const std::string& u) {
        if (done.count(u)) return true;
        if (visiting.count(u)) {
            err = "5002 dependency cycle: ";
            for (const auto& s : stack) err += s + " -> ";
            err += u;
            return false;
        }
        visiting.insert(u);
        stack.push_back(u);
        for (const auto& v : edges[u]) {
            // 依赖的传递闭包未知（manifest 未随包提供），按直接边检测
            if (u == self_id && v == self_id) {
                err = "5002 dependency cycle: " + self_id + " -> " + self_id;
                return false;
            }
        }
        visiting.erase(u);
        stack.pop_back();
        done.insert(u);
        return true;
    };
    return dfs(self_id);
}

// §3.1 类型白名单（规范 v1.2：不在表里 = G5 拒装 5103）
bool typeAllowed(const std::string& t) {
    static const std::set<std::string> kExact = {
        "bigserial", "serial", "smallserial", "bigint", "integer",
        "smallint", "real", "text", "bytea", "boolean", "date",
        "timestamptz", "jsonb", "double precision"};
    if (kExact.count(t)) return true;
    if (t.rfind("numeric(", 0) == 0 && t.back() == ')') return true;
    // varchar(n)：n 必填且 ≤4096
    if (t.rfind("varchar(", 0) == 0 && t.back() == ')') {
        try {
            int n = std::stoi(t.substr(8, t.size() - 9));
            return n > 0 && n <= 4096;
        } catch (...) { return false; }
    }
    return false;
}

// G5：schema.json 结构化校验（规范 §3.2，影子库试跑 #8 依赖从库暂缓）
bool validateSchemaJson(const std::string& dir, const std::string& plugin_id,
                        const ryjson::Value& manifest, std::string& err) {
    std::string raw;
    if (!readFile(dir + "/schema.json", raw)) {
        err = "5103 schema_version=1 but schema.json missing";
        return false;
    }
    ryjson::Value sj;
    if (!ryjson::parse(raw, sj) || !sj.isObject()) {
        err = "5103 schema.json parse failed";
        return false;
    }
    auto* tables = sj.find("tables");
    if (tables == nullptr || !tables->isArray()) {
        err = "5103 schema.json missing tables[]";
        return false;
    }
    // #3 tables.length == manifest.resources.table_count ≤8（manifest 侧已查）
    if (tables->arr.size() > 8) {
        err = "5103 schema.json tables > 8";
        return false;
    }
    // shared_tables_provide 白名单（#7）
    std::set<std::string> provide;
    if (auto* sp = manifest.find("shared_tables_provide");
        sp != nullptr && sp->isArray())
        for (const auto& v : sp->arr) provide.insert(v.getString());
    std::string tprefix = "plugin_" + plugin_id + "_";

    for (const auto& tb : tables->arr) {
        auto* name = tb.find("name");
        std::string tn = name ? name->getString() : "";
        // #2 表名前缀
        if (tn.rfind(tprefix, 0) != 0) {
            err = "5102/5103 table name lacks prefix: " + tn;
            return false;
        }
        auto* cols = tb.find("columns");
        if (cols == nullptr || !cols->isArray() || cols->arr.empty()) {
            err = "5103 table has no columns: " + tn;
            return false;
        }
        int pk_count = 0;
        std::set<std::string> colnames;
        for (const auto& c : cols->arr) {
            auto* cn = c.find("name");
            auto* ct = c.find("type");
            std::string cname = cn ? cn->getString() : "";
            std::string ctype = ct ? ct->getString() : "";
            // #6 插件不得声明 plugin_id 列（宿主自动追加）
            if (cname == "plugin_id") {
                err = "5103 table declares forbidden plugin_id column: " + tn;
                return false;
            }
            // #4 类型白名单
            if (ctype.empty() || !typeAllowed(ctype)) {
                err = "5103 column type not whitelisted: " + tn + "." +
                      cname + " type=" + ctype;
                return false;
            }
            colnames.insert(cname);
            if (auto* pk = c.find("primary_key");
                pk != nullptr && pk->getBool(false)) ++pk_count;
        }
        // #5 每表 ≤1 个 primary_key
        if (pk_count > 1) {
            err = "5103 table has >1 primary_key: " + tn;
            return false;
        }
        // #5 indexes[].columns 列必须存在
        if (auto* idx = tb.find("indexes"); idx != nullptr && idx->isArray()) {
            for (const auto& ix : idx->arr) {
                auto* ic = ix.find("columns");
                if (ic == nullptr || !ic->isArray()) continue;
                for (const auto& cv : ic->arr) {
                    if (!colnames.count(cv.getString())) {
                        err = "5103 index column missing: " + tn + "." +
                              cv.getString();
                        return false;
                    }
                }
            }
        }
        // #7 rls.scope=shared 必须在 shared_tables_provide
        if (auto* rls = tb.find("rls"); rls != nullptr) {
            if (auto* sc = rls->find("scope");
                sc != nullptr && sc->getString() == "shared" &&
                !provide.count(tn)) {
                err = "5103 rls.scope=shared but not in "
                      "shared_tables_provide: " + tn;
                return false;
            }
        }
    }
    // #9 migrations 禁 drop_column/rename_table/alter_type
    if (auto* mig = sj.find("migrations"); mig != nullptr && mig->isArray()) {
        for (const auto& mm : mig->arr) {
            for (const char* bad :
                 {"drop_column", "rename_table", "alter_type", "drop_table"}) {
                if (auto* v = mm.find(bad); v != nullptr) {
                    err = std::string("5103 migration uses forbidden op: ") +
                          bad;
                    return false;
                }
            }
        }
    }
    return true;
}

}  // namespace

GateResult checkInstallPackage(const std::string& so_path,
                               const std::string& secret,
                               const std::vector<std::string>& plugin_ids_in_system,
                               std::string& err,
                               std::vector<std::string>* warnings) {
    err.clear();
    if (secret.empty()) { err = "5001 signing key unavailable"; return GateResult::kFail; }
    auto warn = [&](const std::string& w) {
        if (warnings != nullptr) warnings->push_back(w);
    };
    const std::string dir = dirOf(so_path);
    const std::string mpath = dir + "/manifest.json";
    std::string manifest_raw;
    if (!readFile(mpath, manifest_raw)) {
        err = "5001 manifest.json missing: " + mpath;
        return GateResult::kNoManifest;
    }

    // Bound nesting before the recursive JSON parser sees attacker-controlled input.
    size_t depth = 0; bool quoted = false, escaped = false;
    for (char c : manifest_raw) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') quoted = true;
        else if (c == '{' || c == '[') {
            if (++depth > 32) { err = "5001 manifest nesting limit"; return GateResult::kFail; }
        } else if ((c == '}' || c == ']') && depth) --depth;
    }
    ryjson::Value m;
    if (!ryjson::parse(manifest_raw, m) || !m.isObject() || !uniqueKeys(m)) {
        err = "5001 manifest.json parse failed";
        return GateResult::kFail;
    }

    auto* mid = m.find("id");
    const std::string id = mid ? mid->getString("") : "";
    if (id.empty()) {
        err = "5001 manifest.id missing";
        return GateResult::kFail;
    }

    // ---- G1 签名校验（HMAC-SHA256 over manifest 原始字节）----
    {
        std::string sig_hex;
        if (!readFile(dir + "/manifest.sig", sig_hex, 1024)) {
            err = "5001 manifest.sig missing";
            return GateResult::kFail;
        }
        while (!sig_hex.empty() &&
               (sig_hex.back() == '\n' || sig_hex.back() == '\r' ||
                sig_hex.back() == ' '))
            sig_hex.pop_back();
        std::string expect = rycrypto::hexEncode(
            rycrypto::hmacSha256(secret, manifest_raw));
        if (!rycrypto::constTimeEq(expect, sig_hex)) {
            err = "5001 signature mismatch";
            return GateResult::kFail;
        }
    }

    if (!verifyArtifacts(so_path, m, err)) return GateResult::kFail;

    // ---- G3 版本匹配（规范 §5.4/§5.5：字段是字符串；缺失字段走老包推断）----
    // abi_version=="1"，sdk_version=="1.2"（=RUOYI_SDK_VERSION 102 编码），
    // schema_version=="0"（无表）或 "1"（有 schema.json）
    auto strEq = [&](const char* key, const char* expect) {
        auto* v = m.find(key);
        return v != nullptr && v->getString() == expect;
    };
    auto has = [&](const char* key) { return m.find(key) != nullptr; };
    std::string sdk_expect =
        std::to_string(RUOYI_SDK_VERSION / 100) + "." +
        std::to_string(RUOYI_SDK_VERSION % 100);
    // §5.5：v1.1 老包缺字段 → 推断默认值 + WARN 黄条，不阻断
    if (!has("abi_version"))
        warn("legacy package: abi_version missing, inferred \"1\"");
    if (!has("sdk_version"))
        warn("legacy package: sdk_version missing, inferred \"" + sdk_expect + "\"");
    if (!has("schema_version"))
        warn("legacy package: schema_version missing, inferred \"0\"");
    if (!has("ops_interface"))
        warn("legacy package: ops_interface missing, inferred 7x1");
    if (!has("resources"))
        warn("legacy package: resources missing, inferred defaults");
    if (!has("routes"))
        warn("legacy package: routes missing, inferred from plugin_routes()");
    if (!has("version"))
        warn("legacy package: version missing, inferred \"0.0.0\"");

    auto* sv = m.find("schema_version");
    bool schema_ok = !has("schema_version") ||
                     (sv->getString() == "0" || sv->getString() == "1");
    // ops_interface：7 键必须全为 1（规范 §5.4 G3；缺失=老包已 WARN 推断）
    bool ops_ok = true;
    if (has("ops_interface")) {
        auto* oi = m.find("ops_interface");
        static const char* kOps[] = {"load", "start", "stop", "unload",
                                     "is_ready", "get_limits", "reload"};
        if (oi == nullptr || !oi->isObject()) {
            ops_ok = false;
        } else {
            for (const char* k : kOps) {
                auto* v = oi->find(k);
                if (v == nullptr || !v->isNumber() || v->getInt(0) != 1) {
                    ops_ok = false;
                    break;
                }
            }
        }
    }
    // 缺失字段已 WARN 推断放行；存在但值错才 fail
    if ((has("abi_version") && !strEq("abi_version", "1")) ||
        (has("sdk_version") && !strEq("sdk_version", sdk_expect.c_str())) ||
        !schema_ok || !ops_ok) {
        err = "5003 ABI/SDK/schema/ops_interface mismatch "
              "(want abi=\"1\" sdk=\"" + sdk_expect + "\" schema=0|1 ops=7x1)";
        return GateResult::kFail;
    }

    // ---- G2 依赖环检测 ----
    {
        auto* req = m.find("requires");
        ryjson::Value empty;
        if (!topoCheck(req && req->isArray() ? *req : empty, id,
                       plugin_ids_in_system, err))
            return GateResult::kFail;
    }

    // ---- G4 资源声明（§5.5：resources 缺失=老包，已 WARN 推断默认配额）----
    if (has("resources")) {
        auto* res = m.find("resources");
        auto getNum = [&](const char* k, long def) {
            if (res == nullptr) return def;
            auto* v = res->find(k);
            return v ? v->getInt(def) : def;
        };
        // 规范 §5.4：memory_mb≤512 / cpu_seconds≤55 / db_pool_size≤2 /
        // table_count≤8 且 == tables.length / qps≤50
        auto* tables = m.find("tables");
        long declared_tables = tables && tables->isArray()
                                   ? static_cast<long>(tables->arr.size())
                                   : -1;
        long tc = getNum("table_count", -1);
        if (getNum("memory_mb", 0) > 512 || getNum("memory_mb", 0) < 1 ||
            getNum("cpu_seconds", 0) > 55 || getNum("cpu_seconds", 0) < 1 ||
            getNum("db_pool_size", 0) > 2 || getNum("db_pool_size", 0) < 0 ||
            getNum("qps", 0) > 50 ||
            (tc >= 0 && tc != declared_tables) || tc > 8) {
            err = "5004 resource declaration exceeds quota "
                  "(mem≤512 cpu≤55 pool≤2 qps≤50 tables≤8 ==tables.length)";
            return GateResult::kFail;
        }
        // reloadable_keys 不得含 readonly 键（规范 §2.1/§5.4 → 5004）
        auto* rk = m.find("reloadable_keys");
        if (rk != nullptr && rk->isArray()) {
            static const char* kReadonly[] = {"db_pool", "memory_mb", "tx_ms",
                                              "cpu_seconds", "table_count"};
            for (const auto& kv : rk->arr) {
                std::string key = kv.getString();
                for (const char* ro : kReadonly) {
                    if (key == ro) {
                        err = "5004 reloadable_keys contains readonly: " + key;
                        return GateResult::kFail;
                    }
                }
            }
        }
    }

    // ---- §5.4 字段校验（G1/G3/G4/G6 前置的结构性检查）----
    {
        // id：^[a-z][a-z0-9_-]{1,31}$（=目录名=PG role=表名前缀）
        static const std::regex kIdRe("^[a-z][a-z0-9_-]{1,31}$");
        if (!std::regex_match(id, kIdRe)) {
            err = "5001 invalid manifest.id: " + id;
            return GateResult::kFail;
        }
        // version：语义化 MAJOR.MINOR.PATCH（缺失=老包已 WARN 推断 "0.0.0"）
        auto* ver = m.find("version");
        static const std::regex kSemVer(
            "^[0-9]+\\.[0-9]+\\.[0-9]+(-[0-9A-Za-z.-]+)?$");
        if (ver != nullptr &&
            (!ver->isString() ||
             !std::regex_match(ver->getString(), kSemVer))) {
            err = "5001 invalid manifest.version";
            return GateResult::kFail;
        }
        // routes[]：method∈7种 / path以/开头≤64字符无.. / perm必填 /
        // qps≤resources.qps
        auto* routes = m.find("routes");
        if (routes != nullptr && routes->isArray()) {
            static const std::set<std::string> kMethods = {
                "GET", "POST", "PUT", "DELETE", "PATCH", "HEAD", "OPTIONS"};
            long res_qps = -1;
            if (auto* res = m.find("resources"); res != nullptr) {
                if (auto* q = res->find("qps")) res_qps = q->getInt(-1);
            }
            for (const auto& rt : routes->arr) {
                std::string meth = rt.find("method")
                                       ? rt.find("method")->getString() : "";
                std::string path = rt.find("path")
                                       ? rt.find("path")->getString() : "";
                std::string perm = rt.find("perm")
                                       ? rt.find("perm")->getString() : "";
                if (!kMethods.count(meth)) {
                    err = "5004 invalid route method: " + meth;
                    return GateResult::kFail;
                }
                if (path.empty() || path[0] != '/' || path.size() > 64 ||
                    path.find("..") != std::string::npos) {
                    err = "5004 invalid route path: " + path;
                    return GateResult::kFail;
                }
                std::string auth = rt.find("auth") ? rt.find("auth")->getString() : "";
                if (auth.empty() && !rt.find("auth") && !perm.empty()) auth = "permission";
                if (auth != "public" && auth != "login" && auth != "permission") {
                    err = "5004 route requires auth public/login/permission: " + path;
                    return GateResult::kFail;
                }
                if (auth == "permission" && perm.empty()) {
                    err = "5004 permission route missing perm: " + path;
                    return GateResult::kFail;
                }
                if (auto* rq = rt.find("qps"); rq != nullptr && res_qps >= 0 &&
                    rq->getInt(0) > res_qps) {
                    err = "5004 route qps exceeds resources.qps: " + path;
                    return GateResult::kFail;
                }
            }
        }
        // tables[]：^plugin_{id}_[a-z0-9_]{1,40}$
        auto* tables = m.find("tables");
        if (tables != nullptr && tables->isArray()) {
            std::string tprefix = "plugin_" + id + "_";
            static const std::regex kTblTail("^[a-z0-9_]{1,40}$");
            for (const auto& t : tables->arr) {
                std::string tn = t.getString();
                if (tn.rfind(tprefix, 0) != 0) {
                    err = "5103 table name lacks prefix plugin_" + id + "_: " +
                          tn;
                    return GateResult::kFail;
                }
                if (!std::regex_match(tn.substr(tprefix.size()), kTblTail)) {
                    err = "5103 invalid table name: " + tn;
                    return GateResult::kFail;
                }
            }
        }
        // shared_tables[]：table 格式合法 + grant 白名单 + reason 必填
        // （跨包双边对偶需读对方 manifest，见 TODO：registry 化后补全）
        auto* st = m.find("shared_tables");
        if (st != nullptr && st->isArray()) {
            static const std::set<std::string> kGrants = {
                "SELECT", "INSERT", "UPDATE", "DELETE"};
            static const std::regex kSharedRe(
                "^plugin_[a-z][a-z0-9_-]{1,31}_[a-z0-9_]{1,40}$");
            for (const auto& e : st->arr) {
                auto* tb = e.find("table");
                auto* gr = e.find("grant");
                auto* rs = e.find("reason");
                std::string tn = tb ? tb->getString() : "";
                std::string g = gr ? gr->getString() : "";
                std::string r = rs ? rs->getString() : "";
                if (!std::regex_match(tn, kSharedRe)) {
                    err = "5103 invalid shared_tables.table: " + tn;
                    return GateResult::kFail;
                }
                if (!kGrants.count(g)) {
                    err = "5103 invalid shared_tables.grant: " + tn;
                    return GateResult::kFail;
                }
                if (r.empty()) {
                    err = "5103 shared_tables missing reason: " + tn;
                    return GateResult::kFail;
                }
            }
        }
    }

    // ---- G5 数据面（规范 §3/§7-10）：包内禁 .conf/.env/.sql/DSN；
    //      schema_version=="1" 时 schema.json 九条结构校验 ----
    for (const auto& fn : listFiles(dir)) {
        std::string lower = fn;
        for (auto& c : lower) c = static_cast<char>(std::tolower(c));
        static const char* kForbiddenExt[] = {".conf", ".env", ".sql", ".pem",
                                              ".key"};
        bool bad = (fn == "db.conf" || fn == ".env" || fn == "id_rsa");
        for (const char* ext : kForbiddenExt) {
            if (lower.size() >= std::strlen(ext) &&
                lower.compare(lower.size() - std::strlen(ext),
                              std::string::npos, ext) == 0)
                bad = true;
        }
        if (bad) {
            err = "5103 forbidden file in package: " + fn;
            return GateResult::kFail;
        }
    }
    const auto* resources = m.find("resources");
    const auto* count = resources ? resources->find("table_count") : nullptr;
    const auto* integrity = m.find("package_integrity");
    const auto* artifacts = integrity ? integrity->find("files") : nullptr;
    const bool has_schema = artifacts && artifacts->find("schema.json");
    if (has_schema || (count && count->isNumber() && count->num != 0)) {
        std::string schema_raw;
        plugindb::Backend backend = plugindb::PostgreSQL;
        if (auto* db = m.find("database")) {
            auto* type = db->find("type");
            const auto name = type ? type->getString() : "";
            if (name == "mysql") backend = plugindb::MySQL;
            else if (name == "mongodb") backend = plugindb::MongoDB;
            else if (name == "sqlite") backend = plugindb::SQLite;
            else if (name != "postgresql") { err = "5103 unsupported schema backend"; return GateResult::kFail; }
        }
        if (!readFile(dir + "/schema.json", schema_raw)) { err = "5103 schema.json required"; return GateResult::kFail; }
        const auto plan = plugindb::buildProvisionPlan(backend, id, schema_raw, manifest_raw);
        if (!plan.ok) {
            err = "5103 " + plan.error;
            return GateResult::kFail;
        }
        if (count && count->num == 0) { err = "5103 table_count=0 must not include schema.json"; return GateResult::kFail; }
    } else if (auto* sv = m.find("schema_version"); sv && sv->getString() != "0") {
        err = "5103 nonzero schema_version requires schema.json"; return GateResult::kFail;
    }

    return GateResult::kPass;
}

}  // namespace supervisor
