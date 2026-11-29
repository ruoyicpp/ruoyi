// ============================================================================
// hello.cc — demo 插件（验收 C01 的 curl 目标）
//
// 实现 abi/plugin_abi.h 全部导出：
//   plugin_bind_services / plugin_load / plugin_start / plugin_stop /
//   plugin_unload / plugin_is_ready / plugin_routes
//
// 路由（经网关后外部路径为 /api/plugin/hello/<path>）：
//   GET  /greet   问候（plugin:hello:use）
//   POST /echo    回显请求体 + 网关身份头（plugin:hello:use）
//   GET  /admin   管理员演示路由（plugin:hello:admin → C03 403 测试用）
//   POST /stress  资源压测：{"action":"alloc","mb":600} 触发 C07 内存超限；
//                  {"action":"cpu","seconds":70} 触发 C08 CPU 超限
// ============================================================================
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "../../abi/plugin_abi.h"
#include "../../abi/plugin_sdk.h"

namespace {

const ServiceTable* g_services = nullptr;
volatile int g_state = 0;  // 0=未启动 1=运行中 2=停止中/已停止 3=重载中(A01-g)
std::atomic<int> g_inflight{0};  // 在途请求数（A01-g drain 依据）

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
    if (p != nullptr) {
        std::memcpy(p, s.c_str(), s.size() + 1);
    }
    return p;
}

// ---- handlers（ABI 统一签名 int(*)(const void*, void*)）-----------------

int handleGreet(const void*, void* resp_v) {
    auto* resp = static_cast<ry_http_response*>(resp_v);
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "{\"msg\":\"Hello from hello plugin (sandboxed)\",\"time\":%lld,"
                  "\"abi_version\":%d}",
                  static_cast<long long>(std::time(nullptr)), RUOYI_ABI_VERSION);
    resp->status = 200;
    resp->body = dupToBody(buf);
    resp->content_type = "application/json; charset=utf-8";
    return 0;
}

int handleEcho(const void* req_v, void* resp_v) {
    auto* req = static_cast<const ry_http_request*>(req_v);
    auto* resp = static_cast<ry_http_response*>(resp_v);
    std::string out = "{\"msg\":\"echo from hello plugin\"";
    if (req->uid != nullptr) out += std::string(",\"uid\":\"") + req->uid + "\"";
    if (req->roles != nullptr) out += std::string(",\"roles\":\"") + req->roles + "\"";
    if (req->dept != nullptr) out += std::string(",\"dept\":\"") + req->dept + "\"";
    if (req->trace_id != nullptr) {
        out += std::string(",\"trace_id\":\"") + req->trace_id + "\"";
    }
    if (req->body != nullptr && req->body_len > 0) {
        out += ",\"received\":";
        out.append(req->body, req->body_len);
    }
    out += "}";
    resp->status = 200;
    resp->body = dupToBody(out);
    resp->content_type = "application/json; charset=utf-8";
    return 0;
}

int handleAdmin(const void* req_v, void* resp_v) {
    auto* req = static_cast<const ry_http_request*>(req_v);
    auto* resp = static_cast<ry_http_response*>(resp_v);
    std::string out = "{\"msg\":\"admin-only route reached\",\"uid\":\"";
    out += (req->uid != nullptr) ? req->uid : "?";
    out += "\"}";
    resp->status = 200;
    resp->body = dupToBody(out);
    resp->content_type = "application/json; charset=utf-8";
    return 0;
}

// 极简取整：{"action":"alloc","mb":N} / {"action":"cpu","seconds":N}
std::string jsonField(const char* body, size_t len, const std::string& key) {
    if (body == nullptr) return "";
    std::string s(body, len);
    std::string pat = "\"" + key + "\"";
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

int handleStress(const void* req_v, void* resp_v) {
    auto* req = static_cast<const ry_http_request*>(req_v);
    auto* resp = static_cast<ry_http_response*>(resp_v);
    std::string action = jsonField(req->body, req->body_len, "action");

    if (action == "alloc") {
        long mb = std::atol(jsonField(req->body, req->body_len, "mb").c_str());
        if (mb <= 0) mb = 64;
        // C07：申请超过 512MB rlimit → mmap 失败 / 进程被宿主侧处置
        std::vector<char*> blocks;
        for (long i = 0; i < mb; ++i) {
            char* p = static_cast<char*>(std::malloc(1024 * 1024));
            if (p == nullptr) break;
            std::memset(p, 1, 1024 * 1024);  // 实际触达物理页
            blocks.push_back(p);
        }
        std::string out = "{\"allocated_mb\":" + std::to_string(blocks.size()) + "}";
        resp->status = 200;
        resp->body = dupToBody(out);
        resp->content_type = "application/json; charset=utf-8";
        for (char* p : blocks) std::free(p);
        return 0;
    }

    if (action == "cpu") {
        long seconds = std::atol(jsonField(req->body, req->body_len, "seconds").c_str());
        if (seconds <= 0) seconds = 5;
        // C08：死循环超过 RLIMIT_CPU(55s/58s) → SIGXCPU/SIGKILL
        std::time_t deadline = std::time(nullptr) + seconds;
        volatile unsigned long spin = 0;
        while (std::time(nullptr) < deadline) {
            for (int i = 0; i < 1000000; ++i) ++spin;
        }
        resp->status = 200;
        resp->body = dupToBody("{\"spun\":true}");
        resp->content_type = "application/json; charset=utf-8";
        return 0;
    }

    resp->status = 400;
    resp->body = dupToBody("{\"code\":1002,\"msg\":\"action must be alloc|cpu\"}");
    resp->content_type = "application/json; charset=utf-8";
    return 0;
}

// ---- 路由声明（规范 §2⑧：routes[] 只声明 method/path/perm，
//      执行全走 plugin_handle 单入口）------------------------------------

const ry_route kRoutes[] = {
    {"GET",  "/greet",  "plugin:hello:use"},
    {"POST", "/echo",   "plugin:hello:use"},
    {"GET",  "/admin",  "plugin:hello:admin"},
    {"POST", "/stress", "plugin:hello:use"},
};

// path → 内部 handler（复用上面的 void* 签名实现）
int dispatchLocal(const char* method, const char* path,
                  const ry_http_request* req, ry_http_response* resp) {
    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/greet") == 0)
        return handleGreet(req, resp);
    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/echo") == 0)
        return handleEcho(req, resp);
    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/admin") == 0)
        return handleAdmin(req, resp);
    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/stress") == 0)
        return handleStress(req, resp);
    return RY_ERR_STATE;
}

}  // namespace

// ============================================================================
// ABI 导出（extern "C"，契约 A01）
// ============================================================================
extern "C" {

RY_PLUGIN_EXPORT int plugin_load(const void* st_v, const char* manifest_json) {
    // A01-b：只分配，不建连。G03：SDK 版本不匹配拒绝启动
    const auto* st = static_cast<const ServiceTable*>(st_v);
    if (st == nullptr || st->version != RUOYI_SDK_VERSION) return -1;
    g_services = st;
    (void)manifest_json;
    logInfo("hello plugin loaded");
    return 0;
}

RY_PLUGIN_EXPORT int plugin_get_limits(char** out_json) {
    // 规范 §2.1：declared/observed/hard_cap/headroom/tunable/readonly/verify_cmd
    const char* s =
        "{\"declared\":{\"mem_mb\":64,\"qps\":100,\"db_pool\":1,\"tx_ms\":5000},"
        "\"observed\":{\"mem_mb\":12,\"qps\":0,\"db_pool\":0,\"tx_ms\":0},"
        "\"hard_cap\":{\"mem_mb\":512,\"qps\":500,\"db_pool\":4,\"tx_ms\":30000},"
        "\"headroom\":{\"mem_mb\":0.81,\"qps\":1.0},"
        "\"tunable\":[\"qps\",\"db_pool\"],"
        "\"readonly\":[\"mem_mb\",\"tx_ms\"],"
        "\"verify_cmd\":\"ruoyi-cpp ctl so inspect hello\"}";
    char* p = static_cast<char*>(bodyAlloc(std::strlen(s) + 1));
    if (p == nullptr) return RY_ERR_INTERNAL;
    std::memcpy(p, s, std::strlen(s) + 1);
    if (out_json != nullptr) *out_json = p;
    return 0;
}

RY_PLUGIN_EXPORT int plugin_reload(const char* reason, char** out_report) {
    // A01-g 七步热重启语义（gen 不变）：
    //   1) is_ready→-1（g_state=3 期间 is_ready 返回 -1）
    //   2) drain 在途 ≤3000ms
    //   3) 重读 cfg（cache_get("cfg")）
    //   4) 收缩到声明配额内（demo 无状态，仅记录）
    //   5) SELECT 1 探活（无从库时容忍，记 WARN）
    //   6) ops_report 上报结果
    //   7) is_ready→0
    if (g_services == nullptr) return RY_ERR_STATE;
    g_state = 3;  // 步骤1：ready→-1

    // 步骤2：drain（demo handler 均为瞬时，最多等 3s）
    for (int i = 0; i < 300 && g_inflight.load() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // 步骤3：重读配置覆盖（宿主把 tunable 改动写进 cache:{id}:cfg:override）
    char* cfg = nullptr;
    if (g_services->cache_get != nullptr)
        g_services->cache_get("cfg:override", &cfg);
    if (cfg != nullptr) {
        if (g_services->ops_report != nullptr) {
            std::string rep = std::string("{\"reload_cfg\":") + cfg + "}";
            g_services->ops_report(rep.c_str());
        }
        if (g_services->sdk_free != nullptr) g_services->sdk_free(cfg);
    }

    // 步骤4：收缩——demo 无长连接/无状态，此处仅留痕
    if (g_services->ops_get_quota != nullptr) {
        int mem = 0, qps = 0, pool = 0, tx = 0;
        g_services->ops_get_quota(&mem, &qps, &pool, &tx);
        char qbuf[160];
        std::snprintf(qbuf, sizeof(qbuf),
                      "{\"reload_quota\":{\"mem_mb\":%d,\"qps\":%d,\"pool\":%d,\"tx_ms\":%d}}",
                      mem, qps, pool, tx);
        if (g_services->ops_report != nullptr) g_services->ops_report(qbuf);
    }

    // 步骤5：SELECT 1 探活（从库未配置/不可达时容忍并记 WARN，不阻塞 reload）
    if (g_services->db_query != nullptr) {
        const char* params[] = {nullptr};
        char* js = nullptr;
        int rc = g_services->db_query("SELECT 1", params, 0, &js);
        if (js != nullptr && g_services->sdk_free != nullptr)
            g_services->sdk_free(js);
        if (rc != RY_OK)
            logInfo("hello reload: db probe failed (tolerated, no replica)");
    }

    // 步骤6+7：上报 + 恢复 ready
    g_state = 1;
    logInfo((std::string("hello reload done: ") + (reason ? reason : "?")).c_str());
    if (out_report != nullptr) {
        const char* rep =
            "{\"reload_ms\":0,\"applied_gen\":0,\"changed\":[\"cfg:override\"],"
            "\"steps\":\"ready_off->drain->cfg->shrink->probe->report->ready_on\"}";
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
    // ⑧ 业务单入口：caller_json 已含 uid/roles/dept
    ry_http_request req;
    std::memset(&req, 0, sizeof(req));
    req.method = method;
    req.path = path;
    req.body = body;
    req.body_len = static_cast<size_t>(body_len);
    // caller_json 含 uid/roles/dept；demo 不解析（echo 已透传 body）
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
    if (resp != nullptr) *resp = r.body;          // 所有权移交宿主 sdk_free
    else if (r.body != nullptr && g_services->sdk_free != nullptr)
        g_services->sdk_free(r.body);
    if (resp_len != nullptr)
        *resp_len = r.body != nullptr ? static_cast<int>(std::strlen(r.body)) : 0;
    return RY_OK;
}

// Z17/C27① 冷查回退：cache_get("cfg") miss → db_query plugin_kv
// → cache_set 回填。冷启动期间从库 query==1（其余走 cache）。
// plugin_kv 行级隔离由从库 RLS(app.plugin_id) 自动完成（FT-NS-05）。
void coldReadCfg() {
    if (g_services == nullptr || g_services->cache_get == nullptr) return;
    char* hit = nullptr;
    g_services->cache_get("cfg", &hit);
    if (hit != nullptr) {
        if (g_services->sdk_free != nullptr) g_services->sdk_free(hit);
        return;  // 命中，不打库
    }
    if (g_services->db_query == nullptr) return;
    const char* params[] = {nullptr};
    char* js = nullptr;
    if (g_services->db_query(
            "SELECT v FROM plugin_kv WHERE k='cfg'", params, 0, &js) != RY_OK ||
        js == nullptr) {
        if (js != nullptr && g_services->sdk_free != nullptr)
            g_services->sdk_free(js);
        return;
    }
    // 极简取 rows[0][0]：找 "rows":[[ "v" … 模式（demo 无 JSON 库）
    std::string s(js);
    if (g_services->sdk_free != nullptr) g_services->sdk_free(js);
    size_t rp = s.find("\"rows\"");
    if (rp == std::string::npos) return;
    size_t lb = s.find('[', rp);
    if (lb == std::string::npos) return;
    size_t q1 = s.find('"', lb);
    if (q1 == std::string::npos) return;
    size_t q2 = s.find('"', q1 + 1);
    if (q2 == std::string::npos) return;
    std::string val = s.substr(q1 + 1, q2 - q1 - 1);
    if (val.empty()) return;
    char* cv = dupToBody(val);
    if (cv == nullptr) return;
    if (g_services->cache_set != nullptr)
        g_services->cache_set("cfg", cv, 3600);
    if (g_services->sdk_free != nullptr) g_services->sdk_free(cv);
}

RY_PLUGIN_EXPORT int plugin_start(void) {
    // A01-c：返回前完成所有初始化
    g_state = 1;
    coldReadCfg();  // Z17：cache miss → plugin_kv 冷查 → 回填
    logInfo("hello plugin started");
    return 0;
}

RY_PLUGIN_EXPORT int plugin_stop(int force) {
    // A01-d/e：force=0 ≤3000ms；force=1 ≤500ms（demo 无在途任务，立即完成）
    g_state = 2;
    logInfo(force == 0 ? "hello plugin stopped (graceful)"
                       : "hello plugin stopped (forced)");
    return 0;
}

RY_PLUGIN_EXPORT void plugin_unload(void) {
    g_services = nullptr;
}

RY_PLUGIN_EXPORT int plugin_is_ready(void) {
    // A01-f：0=可接请求；-1=停止中/已停止/重载中（二值化，规范禁止其它返回值）
    return g_state == 1 ? 0 : -1;
}

RY_PLUGIN_EXPORT const ry_route* plugin_routes(size_t* count) {
    if (count != nullptr) *count = sizeof(kRoutes) / sizeof(kRoutes[0]);
    return kRoutes;
}

}  // extern "C"
