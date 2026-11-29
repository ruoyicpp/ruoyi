// ============================================================================
// plugin_loader.cc — 沙箱内插件加载器实现（ABI v1.2 / 规范 §2）
// ============================================================================
#include "plugin_loader.h"
#include "../abi/plugin_document_sdk.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../common/db_guard.h"
#include "../common/db_proto.h"
#include "../common/json.h"
#include "../common/netutil.h"
#include "../common/ryerr.h"
#include "../common/rylog.h"

namespace sandbox {

namespace {

// 沙箱单插件单线程，SDK 回调上下文用静态量承载
std::string g_plugin_id;
int g_last_error = 0;

// ops_get_quota：manifest.resources 声明配额（start() 时解析填充）
int g_quota_mem_mb = 0, g_quota_qps = 0, g_quota_pool = 0, g_quota_tx_ms = 0;

// fd3 运维事件上报（ops_report / ops_request_restart → RYP2 信封，code=0）
void ctlEvent(const std::string& payload_json) {
    if (::fcntl(3, F_GETFD) < 0) return;  // standalone 无 fd3
    std::string env = ryerr::encode(0, 0, "", payload_json);
    (void)rynet::writeFully(3, env.data(), env.size());
}

const char* levelName(int lv) {
    switch (lv) {
        case RY_LOG_DEBUG: return "DEBUG";
        case RY_LOG_INFO:  return "INFO";
        case RY_LOG_WARN:  return "WARN";
        case RY_LOG_ERROR: return "ERROR";
        case RY_LOG_FATAL: return "FATAL";
    }
    return "INFO";
}

// --- ServiceTable 实现（A02 / 规范 §2，17 项）-------------------------

int sdkLogWrite(int level, const char* msg) {
    if (msg == nullptr) msg = "";
    rylog::emit(stdout, levelName(level), g_plugin_id, "", msg);
    return 0;
}

// cache_*：unix socketpair → 宿主 CacheProxy（进程内 TTL store，
// key 前缀 cache:{id}:* 由宿主强制隔离）。fd 由 env RUOYI_SB_CACHE_FD 注入。
int g_cache_fd = -1;

// 同步请求-响应帧（RYDB 帧格式，cache/db 两通道共用）
bool frameRoundTrip(int fd, const std::string& req_json, ryjson::Value& resp) {
    if (fd < 0) return false;
    std::string pkt = dbproto::encodeFrame(req_json);
    if (!rynet::writeFully(fd, pkt.data(), pkt.size())) return false;
    char hdr[8];
    size_t got = 0;
    while (got < 8) {
        ssize_t n = ::recv(fd, hdr + got, 8 - got, 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    uint32_t magic = 0, len = 0;
    const char* p = hdr;
    const char* end = hdr + 8;
    dbproto::get32(p, end, magic);
    dbproto::get32(p, end, len);
    if (magic != dbproto::kMagic || len > (16u << 20)) return false;
    std::string payload(len, '\0');
    got = 0;
    while (got < len) {
        ssize_t n = ::recv(fd, &payload[got], len - got, 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return ryjson::parse(payload, resp);
}

int sdkCacheGet(const char* key, char** val_out) {
    if (val_out != nullptr) *val_out = nullptr;
    if (key == nullptr) { g_last_error = RY_ERR_INTERNAL; return -1; }
    if (g_cache_fd < 0) { g_last_error = 5201; return -1; }

    ryjson::Value req = ryjson::Value::makeObject();
    req.set("op", ryjson::Value::makeString("get"));
    req.set("key", ryjson::Value::makeString(key));
    ryjson::Value resp;
    if (!frameRoundTrip(g_cache_fd, ryjson::dump(req), resp) ||
        !resp.isObject()) {
        g_last_error = 5201;
        return -1;
    }
    auto* ok = resp.find("ok");
    if (ok == nullptr || !ok->getBool(false)) {
        g_last_error = 5201;
        return -1;
    }
    auto* hit = resp.find("hit");
    if (hit == nullptr || !hit->getBool(false)) return 1;  // miss → 1
    auto* vv = resp.find("val");
    std::string val = vv ? vv->getString() : "";
    char* p = static_cast<char*>(std::malloc(val.size() + 1));  // sdk_malloc==malloc
    if (p == nullptr) { g_last_error = RY_ERR_INTERNAL; return -1; }
    std::memcpy(p, val.c_str(), val.size() + 1);
    if (val_out != nullptr) *val_out = p;
    else std::free(p);
    return 0;
}

int sdkCacheSet(const char* key, const char* val, int ttl_sec) {
    if (key == nullptr || val == nullptr) { g_last_error = RY_ERR_INTERNAL; return -1; }
    if (g_cache_fd < 0) { g_last_error = 5201; return -1; }
    ryjson::Value req = ryjson::Value::makeObject();
    req.set("op", ryjson::Value::makeString("set"));
    req.set("key", ryjson::Value::makeString(key));
    req.set("val", ryjson::Value::makeString(val));
    if (ttl_sec > 0) req.set("ttl", ryjson::Value::makeNumber(ttl_sec));
    ryjson::Value resp;
    if (!frameRoundTrip(g_cache_fd, ryjson::dump(req), resp) ||
        !resp.isObject()) {
        g_last_error = 5201;
        return -1;
    }
    auto* ok = resp.find("ok");
    if (ok == nullptr || !ok->getBool(false)) { g_last_error = 5201; return -1; }
    return 0;
}

int sdkCacheDel(const char* key) {
    if (key == nullptr) { g_last_error = RY_ERR_INTERNAL; return -1; }
    if (g_cache_fd < 0) { g_last_error = 5201; return -1; }
    ryjson::Value req = ryjson::Value::makeObject();
    req.set("op", ryjson::Value::makeString("del"));
    req.set("key", ryjson::Value::makeString(key));
    ryjson::Value resp;
    if (!frameRoundTrip(g_cache_fd, ryjson::dump(req), resp) ||
        !resp.isObject()) {
        g_last_error = 5201;
        return -1;
    }
    auto* ok = resp.find("ok");
    if (ok == nullptr || !ok->getBool(false)) { g_last_error = 5201; return -1; }
    return 0;
}

// db_*：unix socketpair 代理通道（Z12-Z32）。
// fd 由宿主 spawnLocked 创建并经 env RUOYI_SB_DB_FD 传入；
// 沙箱内无 libpq、无 DSN、无密码（Z16/Z21/Z32 天然满足）。
int g_db_fd = -1;
int g_db_seq = 0;

namespace {
// 守卫用：params[] 按 $n 顺序内联为字面量（仅用于词法扫描，
// 实际执行走宿主 PQexecParams 参数化，不经此路径）
std::string joinSqlParams(const char* sql, const char** params, int n) {
    if (params == nullptr || n <= 0) return sql ? sql : "";
    std::string out = sql;
    for (int i = 0; i < n; ++i) {
        std::string ph = "$" + std::to_string(i + 1);
        std::string lit = "'";
        for (const char* p = params[i]; p && *p; ++p) {
            if (*p == '\'') lit += "''";
            else lit += *p;
        }
        lit += "'";
        size_t pos = 0;
        while ((pos = out.find(ph, pos)) != std::string::npos) {
            out.replace(pos, ph.size(), lit);
            pos += lit.size();
        }
    }
    return out;
}
}  // namespace

// 同步请求-响应：发一帧收一帧（沙箱单线程，无并发问题）
bool dbRoundTrip(const std::string& req_json, ryjson::Value& resp) {
    return frameRoundTrip(g_db_fd, req_json, resp);
}

std::string dbRequest(const char* op, const char* sql,
                      const char** params, int n) {
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("op", ryjson::Value::makeString(op));
    v.set("id", ryjson::Value::makeNumber(++g_db_seq));
    if (sql != nullptr) v.set("sql", ryjson::Value::makeString(sql));
    if (params != nullptr && n > 0) {
        ryjson::Value pa = ryjson::Value::makeArray();
        for (int i = 0; i < n; ++i)
            pa.arr.push_back(ryjson::Value::makeString(params[i] ? params[i] : ""));
        v.set("params", pa);
    }
    return ryjson::dump(v);
}

// out_json 约定（规范 §2）：{"cols":[..],"rows":[[..]],"truncated":bool}
int sdkDbQuery(const char* sql, const char** params, int n, char** out_json) {
    if (out_json != nullptr) *out_json = nullptr;
    if (sql == nullptr) { g_last_error = RY_ERR_INTERNAL; return -1; }
    std::string full = joinSqlParams(sql, params, n);
    dbguard::Verdict v = dbguard::checkQuery(full, g_plugin_id, false);
    if (!v.ok) { g_last_error = v.err_code; return -1; }
    if (g_db_fd < 0) { g_last_error = 5201; return -1; }

    ryjson::Value resp;
    if (!dbRoundTrip(dbRequest("query", sql, params, n), resp) ||
        !resp.isObject()) {
        g_last_error = 5201;
        return -1;
    }
    auto* ok = resp.find("ok");
    if (ok == nullptr || !ok->getBool(false)) {
        g_last_error = resp.find("code") ? resp.find("code")->getInt(5201) : 5201;
        return -1;
    }
    if (out_json != nullptr) {
        ryjson::Value out = ryjson::Value::makeObject();
        if (auto* c = resp.find("cols")) out.set("cols", *c);
        if (auto* r = resp.find("rows")) out.set("rows", *r);
        if (auto* t = resp.find("truncated")) out.set("truncated", *t);
        std::string js = ryjson::dump(out);
        char* p = static_cast<char*>(std::malloc(js.size() + 1));  // sdk_malloc==malloc
        if (p != nullptr) {
            std::memcpy(p, js.c_str(), js.size() + 1);
            *out_json = p;
        }
    }
    return 0;
}

int sdkDbQueryEx(const char* sql, const char** params, int n,
                 char** out_json, int* out_rows, int* truncated) {
    if (out_rows != nullptr) *out_rows = 0;
    if (truncated != nullptr) *truncated = 0;
    int rc = sdkDbQuery(sql, params, n, out_json);
    if (rc == 0 && out_json != nullptr && *out_json != nullptr) {
        ryjson::Value v;
        if (ryjson::parse(*out_json, v)) {
            if (auto* r = v.find("rows"); r != nullptr && r->isArray()) {
                if (out_rows != nullptr) *out_rows = static_cast<int>(r->arr.size());
            }
            if (auto* t = v.find("truncated"); t != nullptr)
                if (truncated != nullptr) *truncated = t->getBool(false) ? 1 : 0;
        }
    }
    return rc;
}

int sdkDbExecute(const char* sql, const char** params, int n, int* affected) {
    if (affected != nullptr) *affected = 0;
    if (sql == nullptr) { g_last_error = RY_ERR_INTERNAL; return -1; }
    std::string full = joinSqlParams(sql, params, n);
    dbguard::Verdict v = dbguard::checkExecute(full, g_plugin_id, false);
    if (!v.ok) { g_last_error = v.err_code; return -1; }
    if (g_db_fd < 0) { g_last_error = 5201; return -1; }

    ryjson::Value resp;
    if (!dbRoundTrip(dbRequest("execute", sql, params, n), resp) ||
        !resp.isObject()) {
        g_last_error = 5201;
        return -1;
    }
    auto* ok = resp.find("ok");
    if (ok == nullptr || !ok->getBool(false)) {
        g_last_error = resp.find("code") ? resp.find("code")->getInt(5201) : 5201;
        return -1;
    }
    if (affected != nullptr) {
        if (auto* a = resp.find("affected")) *affected = a->getInt(0);
    }
    return 0;
}

namespace {
int dbSimpleOp(const char* op) {
    if (g_db_fd < 0) { g_last_error = 5201; return -1; }
    ryjson::Value resp;
    if (!dbRoundTrip(dbRequest(op, nullptr, nullptr, 0), resp) ||
        !resp.isObject()) {
        g_last_error = 5201;
        return -1;
    }
    auto* ok = resp.find("ok");
    if (ok == nullptr || !ok->getBool(false)) {
        g_last_error = resp.find("code") ? resp.find("code")->getInt(5201) : 5201;
        return -1;
    }
    return 0;
}
}  // namespace

int sdkDocumentOperation(const char* op, const char* collection,
                         const char* request_json, char** out_json) {
    if (out_json) *out_json = nullptr;
    if (!op || !collection || !request_json || !out_json || g_db_fd < 0) return -1;
    const std::string operation(op), name(collection), raw(request_json);
    if ((operation != "find" && operation != "insert" && operation != "update" && operation != "delete") ||
        name.empty() || name.size() > 128 || raw.size() > 64 * 1024) return -1;
    size_t depth = 0; bool quoted = false, escaped = false;
    for (char ch : raw) {
        if (quoted) { if (escaped) escaped = false; else if (ch == '\\') escaped = true; else if (ch == '"') quoted = false; }
        else if (ch == '"') quoted = true;
        else if ((ch == '{' || ch == '[') && ++depth > 32) return -1;
        else if ((ch == '}' || ch == ']') && depth) --depth;
    }
    ryjson::Value document;
    if (!ryjson::parse(raw, document) || !document.isObject()) return -1;
    ryjson::Value request = ryjson::Value::makeObject();
    request.set("op", ryjson::Value::makeString(operation));
    request.set("collection", ryjson::Value::makeString(name));
    request.set("document", std::move(document));
    ryjson::Value response;
    if (!dbRoundTrip(ryjson::dump(request), response) || !response.isObject()) return -1;
    const std::string json = ryjson::dump(response);
    auto* memory = static_cast<char*>(std::malloc(json.size() + 1));
    if (!memory) return -1;
    std::memcpy(memory, json.c_str(), json.size() + 1); *out_json = memory;
    const auto* ok = response.find("ok");
    return ok && ok->getBool(false) ? 0 : -1;
}

int sdkDbBegin()    { return dbSimpleOp("begin"); }
int sdkDbCommit()   { return dbSimpleOp("commit"); }
int sdkDbRollback() { return dbSimpleOp("rollback"); }

// 运维面回调
int sdkOpsGetQuota(int* mem, int* qps, int* pool, int* tx) {
    // 规范 §2：宿主算好的当前生效配额；此处回 manifest 声明值
    // （灰度系数/降档由宿主侧 resources 下发，TODO 阶段6 接动态配额）
    if (mem) *mem = g_quota_mem_mb;
    if (qps) *qps = g_quota_qps;
    if (pool) *pool = g_quota_pool;
    if (tx) *tx = g_quota_tx_ms;
    return 0;
}
int sdkOpsReport(const char* json_kv) {
    // "详情→插件自述"卡片数据源：经 fd3 信封推给宿主（code=0 运维事件）
    std::string kv = json_kv ? json_kv : "";
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("op", ryjson::Value::makeString("ops_report"));
    ryjson::Value inner;
    if (!kv.empty() && ryjson::parse(kv, inner))
        v.set("kv", std::move(inner));
    else
        v.set("kv", ryjson::Value::makeString(kv));
    ctlEvent(ryjson::dump(v));
    return 0;
}
int sdkOpsRequestRestart(const char* reason) {
    rylog::emit(stdout, "WARN", g_plugin_id, "",
                std::string("ops_request_restart: ") +
                    (reason ? reason : ""));
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("op", ryjson::Value::makeString("request_restart"));
    v.set("reason", ryjson::Value::makeString(reason ? reason : ""));
    ctlEvent(ryjson::dump(v));
    return 0;
}

void* sdkMalloc(size_t n) { return std::malloc(n); }
void  sdkFree(void* p)    { std::free(p); }

}  // namespace

PluginLoader::~PluginLoader() {
    if (handle_ != nullptr) {
        stopAndUnload(1);
    }
}

bool PluginLoader::start(const std::string& so_path, const std::string& plugin_id,
                         const std::string& manifest_json, std::string& err) {
    g_plugin_id = plugin_id;
    plugin_id_ = plugin_id;

    // Z12：宿主注入的从库代理 fd（无则 db_* 全部 5201）
    if (const char* e = std::getenv("RUOYI_SB_DB_FD")) {
        g_db_fd = std::atoi(e);
    }
    if (const char* e = std::getenv("RUOYI_SB_CACHE_FD")) {
        g_cache_fd = std::atoi(e);
    }

    // ops_get_quota：解析 manifest.resources 声明配额（宿主算好的生效值
    // 由灰度/降档层覆盖，当前用声明值）
    {
        ryjson::Value mv;
        if (!manifest_json.empty() && ryjson::parse(manifest_json, mv)) {
            if (auto* res = mv.find("resources"); res != nullptr) {
                if (auto* v = res->find("memory_mb")) g_quota_mem_mb = v->getInt(0);
                if (auto* v = res->find("qps"))        g_quota_qps = v->getInt(0);
                if (auto* v = res->find("db_pool_size")) g_quota_pool = v->getInt(0);
                if (auto* v = res->find("cpu_seconds")) g_quota_tx_ms = v->getInt(0) * 1000;
            }
        }
    }

    handle_ = ::dlopen(so_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle_ == nullptr) {
        err = std::string("dlopen: ") + ::dlerror();
        return false;
    }

    auto sym = [&](const char* name) -> void* {
        ::dlerror();
        return ::dlsym(handle_, name);
    };

    fn_load_        = reinterpret_cast<int (*)(const void*, const char*)>(sym("plugin_load"));
    fn_start_       = reinterpret_cast<int (*)(void)>(sym("plugin_start"));
    fn_stop_        = reinterpret_cast<int (*)(int)>(sym("plugin_stop"));
    fn_unload_      = reinterpret_cast<void (*)(void)>(sym("plugin_unload"));
    fn_is_ready_    = reinterpret_cast<int (*)(void)>(sym("plugin_is_ready"));
    fn_get_limits_  = reinterpret_cast<int (*)(char**)>(sym("plugin_get_limits"));
    fn_reload_      = reinterpret_cast<int (*)(const char*, char**)>(sym("plugin_reload"));
    fn_handle_      = reinterpret_cast<int (*)(const char*, const char*, const char*,
                                             const char*, int, char**, int*)>(
        sym("plugin_handle"));
    fn_routes_      = reinterpret_cast<const ry_route* (*)(size_t*)>(sym("plugin_routes"));

    // 规范 §2：七个 OPS 缺一 → G3 拒装；plugin_handle ⑧ 为业务入口（必需）
    if (fn_load_ == nullptr || fn_start_ == nullptr || fn_stop_ == nullptr ||
        fn_unload_ == nullptr || fn_is_ready_ == nullptr ||
        fn_get_limits_ == nullptr || fn_reload_ == nullptr ||
        fn_handle_ == nullptr) {
        err = "missing ABI exports (need 7 OPS: load/start/stop/unload/"
              "is_ready/get_limits/reload)";
        ::dlclose(handle_);
        handle_ = nullptr;
        return false;
    }

    // ServiceTable 装配（A02）：version 不匹配插件应拒绝（G03）
    std::memset(&services_, 0, sizeof(services_));
    services_.version       = RUOYI_SDK_VERSION;  // 102
    services_.log_write     = &sdkLogWrite;
    services_.cache_get     = &sdkCacheGet;
    services_.cache_set     = &sdkCacheSet;
    services_.cache_del     = &sdkCacheDel;
    services_.db_query      = &sdkDbQuery;
    services_.db_query_ex   = &sdkDbQueryEx;
    services_.db_execute    = &sdkDbExecute;
    services_.db_begin      = &sdkDbBegin;
    services_.db_commit     = &sdkDbCommit;
    services_.db_rollback   = &sdkDbRollback;
    services_.ops_get_quota = &sdkOpsGetQuota;
    services_.ops_report    = &sdkOpsReport;
    services_.ops_request_restart = &sdkOpsRequestRestart;
    services_.sdk_malloc    = &sdkMalloc;
    services_.sdk_free      = &sdkFree;

    if (auto bind_document = reinterpret_cast<ry_bind_document_services_fn>(sym("plugin_bind_document_services"))) {
        static const RyDocumentServices document_services = {
            RUOYI_DOCUMENT_SDK_VERSION, sizeof(RyDocumentServices),
            &sdkDocumentOperation, &sdkFree
        };
        if (bind_document(&document_services) != 0) {
            err = "document SDK binding rejected";
            ::dlclose(handle_); handle_ = nullptr; return false;
        }
    }
    // plugin_load(&services, manifest_json)：插件必须拷贝结构体
    if (fn_load_(&services_, manifest_json.empty() ? nullptr : manifest_json.c_str()) != 0) {
        err = "plugin_load failed (A01-b / RY_ERR_*)";
        ::dlclose(handle_);
        handle_ = nullptr;
        return false;
    }
    if (fn_start_() != 0) {
        err = "plugin_start failed (A01-c)";
        fn_unload_();
        ::dlclose(handle_);
        handle_ = nullptr;
        return false;
    }

    routes_.clear();
    if (fn_routes_ != nullptr) {
        size_t count = 0;
        const ry_route* rt = fn_routes_(&count);
        if (rt != nullptr)
            for (size_t i = 0; i < count; ++i) routes_.push_back(rt[i]);
    }
    started_ = true;
    return true;
}

void PluginLoader::stopAndUnload(int force) {
    if (handle_ == nullptr) return;
    if (started_ && fn_stop_ != nullptr) {
        fn_stop_(force);  // A01-d/e：force=0 ≤3000ms；force=1 ≤500ms
    }
    if (fn_unload_ != nullptr) fn_unload_();
    ::dlclose(handle_);
    handle_ = nullptr;
    started_ = false;
    routes_.clear();
}

bool PluginLoader::ready() const {
    if (!started_ || fn_is_ready_ == nullptr) return false;
    return fn_is_ready_() == 0;  // A01-f：0/-1 二值
}

std::string PluginLoader::getLimitsJson() {
    if (!started_ || fn_get_limits_ == nullptr) return "";
    char* p = nullptr;
    if (fn_get_limits_(&p) != 0 || p == nullptr) return "";
    std::string s(p);
    services_.sdk_free(p);
    return s;
}

int PluginLoader::reload(const char* reason, std::string* out_report) {
    if (!started_ || fn_reload_ == nullptr) return RY_ERR_STATE;
    char* rep = nullptr;
    int rc = fn_reload_(reason ? reason : "manual_console", &rep);
    if (out_report != nullptr) {
        out_report->clear();
        if (rep != nullptr) {
            *out_report = rep;
            services_.sdk_free(rep);
        }
    } else if (rep != nullptr) {
        services_.sdk_free(rep);
    }
    return rc;
}

DispatchResult PluginLoader::dispatch(const std::string& method,
                                      const std::string& path,
                                      const ry_http_request& req) {
    DispatchResult res;
    if (!started_ || fn_handle_ == nullptr) return res;

    // 规范 §2⑧：routes[] 只做预注册声明（method+path），命中才放行 handle
    bool route_ok = routes_.empty();  // 无声明表时宽松（开发兜底）
    for (const auto& r : routes_) {
        if (r.method != nullptr && r.path != nullptr &&
            method == r.method && path == r.path) {
            route_ok = true;
            break;
        }
    }
    if (!route_ok) return res;  // matched=false → 沙箱回 404
    res.matched = true;

    // caller_json：宿主已剥 JWT，注入 uid/roles/dept
    std::string caller = "{\"uid\":\"";
    caller += (req.uid != nullptr) ? req.uid : "";
    caller += "\",\"roles\":\"";
    caller += (req.roles != nullptr) ? req.roles : "";
    caller += "\",\"dept\":\"";
    caller += (req.dept != nullptr) ? req.dept : "";
    caller += "\"}";

    char* resp = nullptr;
    int resp_len = 0;
    int rc = fn_handle_(method.c_str(), path.c_str(), caller.c_str(),
                        req.body, static_cast<int>(req.body_len),
                        &resp, &resp_len);
    if (rc != 0) {
        if (resp != nullptr) services_.sdk_free(resp);
        res.status = 500;  // Q04 1001 handler 业务错
        res.body = "{\"code\":1001,\"msg\":\"plugin handler failed\"}";
        return res;
    }
    res.status = 200;
    if (resp != nullptr && resp_len > 0) {
        res.body.assign(resp, static_cast<size_t>(resp_len));
        services_.sdk_free(resp);
    }
    res.content_type = "application/json; charset=utf-8";
    return res;
}

}  // namespace sandbox
