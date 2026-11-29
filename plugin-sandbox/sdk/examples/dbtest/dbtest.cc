// ============================================================================
// dbtest.cc — 数据库联通性测试插件（验收清单第 4 条：真实 DB provisioner）
//
// 路由（均 public 无鉴权，外部 /api/plugin/dbtest/<path>）：
//   GET  /ping    存活探针
//   GET  /query   db_query_ex SELECT（验证从库连接 + provisioned schema）
//   POST /insert  db_execute INSERT INTO plugin_dbtest_items（验证写路径）
//   POST /tx      db_begin + insert + commit（验证事务）
// ============================================================================
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "../../abi/plugin_abi.h"
#include "../../abi/plugin_sdk.h"

namespace {

const ServiceTable* g_services = nullptr;
volatile int g_state = 0;
std::atomic<int> g_inflight{0};

void* bodyAlloc(size_t n) {
    return (g_services != nullptr && g_services->sdk_malloc != nullptr)
               ? g_services->sdk_malloc(n)
               : std::malloc(n);
}

void logInfo(const char* msg) {
    if (g_services != nullptr && g_services->log_write != nullptr) {
        g_services->log_write(RY_LOG_INFO, msg);
    }
}

char* dupToBody(const std::string& s) {
    char* p = static_cast<char*>(bodyAlloc(s.size() + 1));
    if (p != nullptr) std::memcpy(p, s.c_str(), s.size() + 1);
    return p;
}

void respond(ry_http_response* resp, int status, const std::string& json) {
    resp->status = status;
    resp->body = dupToBody(json);
    resp->content_type = "application/json; charset=utf-8";
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

// 极简取 body 里的 "label":"..." 字段
std::string jsonField(const char* body, size_t len, const char* key) {
    if (body == nullptr) return "";
    std::string s(body, len);
    std::string pat = std::string("\"") + key + "\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return "";
    p = s.find(':', p);
    if (p == std::string::npos) return "";
    ++p;
    while (p < s.size() && (s[p] == ' ' || s[p] == '"')) ++p;
    size_t e = p;
    while (e < s.size() && s[e] != ',' && s[e] != '}' && s[e] != '"') ++e;
    return s.substr(p, e - p);
}

int handlePing(const void*, void* resp_v) {
    auto* resp = static_cast<ry_http_response*>(resp_v);
    respond(resp, 200, "{\"msg\":\"dbtest alive\",\"state\":" +
                         std::to_string(g_state) + "}");
    return 0;
}

// GET /query → SELECT count + 当前库/用户（验证连接与 schema 可见性）
int handleQuery(const void*, void* resp_v) {
    auto* resp = static_cast<ry_http_response*>(resp_v);
    if (g_services->db_query_ex == nullptr) {
        respond(resp, 503, "{\"code\":5201,\"msg\":\"db_query_ex unavailable\"}");
        return 0;
    }
    const char* sql =
        "SELECT current_database(), current_user, "
        "(SELECT count(*) FROM plugin_dbtest_items)";
    char* js = nullptr;
    int rows = 0, truncated = 0;
    int rc = g_services->db_query_ex(sql, nullptr, 0, &js, &rows, &truncated);
    if (js != nullptr) {
        std::string out = "{\"rc\":" + std::to_string(rc) +
                          ",\"rows\":" + std::to_string(rows) +
                          ",\"truncated\":" + std::to_string(truncated) +
                          ",\"result\":" + std::string(js) + "}";
        if (g_services->sdk_free != nullptr) g_services->sdk_free(js);
        respond(resp, rc == RY_OK ? 200 : 502, out);
    } else {
        respond(resp, 502, "{\"rc\":" + std::to_string(rc) +
                               ",\"msg\":\"db_query_ex returned null\"}");
    }
    return 0;
}

// POST /insert {"label":"x"} → INSERT 一行
int handleInsert(const void* req_v, void* resp_v) {
    auto* req = static_cast<const ry_http_request*>(req_v);
    auto* resp = static_cast<ry_http_response*>(resp_v);
    std::string label = jsonField(req->body, req->body_len, "label");
    if (label.empty()) label = "anon";
    if (g_services->db_execute == nullptr) {
        respond(resp, 503, "{\"code\":5201,\"msg\":\"db_execute unavailable\"}");
        return 0;
    }
    const char* sql = "INSERT INTO plugin_dbtest_items(label) VALUES ($1)";
    std::string lv = label;
    const char* params[] = {lv.c_str()};
    int affected = 0;
    int rc = g_services->db_execute(sql, params, 1, &affected);
    respond(resp, rc == RY_OK ? 200 : 502,
            "{\"rc\":" + std::to_string(rc) +
                ",\"affected\":" + std::to_string(affected) +
                ",\"label\":\"" + jsonEscape(label) + "\"}");
    return 0;
}

// POST /tx {"label":"x"} → begin + insert + commit
int handleTx(const void* req_v, void* resp_v) {
    auto* req = static_cast<const ry_http_request*>(req_v);
    auto* resp = static_cast<ry_http_response*>(resp_v);
    if (g_services->db_begin == nullptr || g_services->db_commit == nullptr ||
        g_services->db_execute == nullptr) {
        respond(resp, 503, "{\"code\":5201,\"msg\":\"tx ops unavailable\"}");
        return 0;
    }
    std::string label = jsonField(req->body, req->body_len, "label");
    if (label.empty()) label = "tx-anon";
    int rc = g_services->db_begin();
    std::string steps = "begin:" + std::to_string(rc);
    if (rc == RY_OK) {
        const char* sql = "INSERT INTO plugin_dbtest_items(label) VALUES ($1)";
        std::string lv = label + "-tx";
        const char* params[] = {lv.c_str()};
        int affected = 0;
        rc = g_services->db_execute(sql, params, 1, &affected);
        steps += ",insert:" + std::to_string(rc) +
                 (rc == RY_OK ? ",affected:" + std::to_string(affected) : "");
        int crc = (rc == RY_OK) ? g_services->db_commit() : g_services->db_rollback();
        steps += rc == RY_OK ? ",commit:" + std::to_string(crc)
                             : ",rollback:" + std::to_string(crc);
    }
    respond(resp, 200, "{\"steps\":\"" + steps + "\"}");
    return 0;
}

const ry_route kRoutes[] = {
    {"GET",  "/ping",   ""},
    {"GET",  "/query",  ""},
    {"POST", "/insert", ""},
    {"POST", "/tx",     ""},
};

int dispatchLocal(const char* method, const char* path,
                  const ry_http_request* req, ry_http_response* resp) {
    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/ping") == 0)
        return handlePing(req, resp);
    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/query") == 0)
        return handleQuery(req, resp);
    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/insert") == 0)
        return handleInsert(req, resp);
    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/tx") == 0)
        return handleTx(req, resp);
    return RY_ERR_STATE;
}

}  // namespace

extern "C" {

RY_PLUGIN_EXPORT int plugin_load(const void* st_v, const char* manifest_json) {
    const auto* st = static_cast<const ServiceTable*>(st_v);
    if (st == nullptr || st->version != RUOYI_SDK_VERSION) return -1;
    g_services = st;
    (void)manifest_json;
    logInfo("dbtest plugin loaded");
    return 0;
}

RY_PLUGIN_EXPORT int plugin_get_limits(char** out_json) {
    const char* s =
        "{\"declared\":{\"mem_mb\":64,\"qps\":20,\"db_pool\":1,\"tx_ms\":5000},"
        "\"observed\":{\"mem_mb\":8,\"qps\":0,\"db_pool\":0,\"tx_ms\":0},"
        "\"hard_cap\":{\"mem_mb\":256,\"qps\":100,\"db_pool\":2,\"tx_ms\":30000},"
        "\"headroom\":{\"mem_mb\":0.9,\"qps\":1.0},"
        "\"tunable\":[\"qps\",\"db_pool\"],"
        "\"readonly\":[\"mem_mb\",\"tx_ms\"],"
        "\"verify_cmd\":\"ruoyi-cpp ctl so inspect dbtest\"}";
    char* p = static_cast<char*>(bodyAlloc(std::strlen(s) + 1));
    if (p == nullptr) return RY_ERR_INTERNAL;
    std::memcpy(p, s, std::strlen(s) + 1);
    if (out_json != nullptr) *out_json = p;
    return 0;
}

RY_PLUGIN_EXPORT int plugin_reload(const char* reason, char** out_report) {
    if (g_services == nullptr) return RY_ERR_STATE;
    g_state = 3;
    for (int i = 0; i < 300 && g_inflight.load() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    g_state = 1;
    logInfo((std::string("dbtest reload done: ") + (reason ? reason : "?")).c_str());
    if (out_report != nullptr) {
        const char* rep = "{\"reload_ms\":0,\"steps\":\"drain->ready\"}";
        char* p = static_cast<char*>(bodyAlloc(std::strlen(rep) + 1));
        if (p != nullptr) {
            std::memcpy(p, rep, std::strlen(rep) + 1);
            *out_report = p;
        }
    }
    return RY_OK;
}

RY_PLUGIN_EXPORT int plugin_handle(const char* method, const char* path,
                                   const char* caller_json,
                                   const char* body, int body_len,
                                   char** resp, int* resp_len) {
    ry_http_request req;
    std::memset(&req, 0, sizeof(req));
    req.method = method;
    req.path = path;
    req.body = body;
    req.body_len = static_cast<size_t>(body_len);
    (void)caller_json;

    g_inflight.fetch_add(1);
    ry_http_response r;
    std::memset(&r, 0, sizeof(r));
    int rc = dispatchLocal(method, path, &req, &r);
    g_inflight.fetch_sub(1);
    if (rc != 0) {
        if (r.body != nullptr && g_services->sdk_free != nullptr)
            g_services->sdk_free(r.body);
        return rc;
    }
    if (resp != nullptr) *resp = r.body;
    else if (r.body != nullptr && g_services->sdk_free != nullptr)
        g_services->sdk_free(r.body);
    if (resp_len != nullptr)
        *resp_len = r.body != nullptr ? static_cast<int>(std::strlen(r.body)) : 0;
    return RY_OK;
}

RY_PLUGIN_EXPORT int plugin_start(void) {
    g_state = 1;
    logInfo("dbtest plugin started");
    return 0;
}

RY_PLUGIN_EXPORT int plugin_stop(int force) {
    g_state = 2;
    logInfo(force == 0 ? "dbtest plugin stopped (graceful)"
                       : "dbtest plugin stopped (forced)");
    return 0;
}

RY_PLUGIN_EXPORT void plugin_unload(void) { g_services = nullptr; }

RY_PLUGIN_EXPORT int plugin_is_ready(void) { return g_state == 1 ? 0 : -1; }

RY_PLUGIN_EXPORT const ry_route* plugin_routes(size_t* count) {
    if (count != nullptr) *count = sizeof(kRoutes) / sizeof(kRoutes[0]);
    return kRoutes;
}

}  // extern "C"
