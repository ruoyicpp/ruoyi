// ============================================================================
// crashdemo.cc — 崩溃行为示例插件（SDK 示例，非生产代码）
//
// 用途：演示宿主对插件崩溃的处理（契约 C04/C12/W08）：
//   - kill 插件进程 → 宿主 waitpid 检出 → 指数退避自动重启
//   - 连续 5 次崩溃 → Failed 熔断，停止自动拉起，需人工处理
//
// 路由（public 免登录，外部 /api/plugin/crashdemo/<path>）：
//   GET  /ping    存活探针（带 crash 计数）
//   GET  /crash   故意 abort() —— 演示 SIGABRT 崩溃恢复
//   GET  /segv    故意解引用空指针 —— 演示 SIGSEGV
//   GET  /hang    死循环 60s —— 演示 drain 超时/看门狗路径
//
// ⚠️ 这就是"不要学"的反面教材：真实插件应捕获异常、
//    不允许未处理崩溃逃逸到进程边界。
// ============================================================================
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "plugin_abi.h"
#include "plugin_sdk.h"

namespace {

const ServiceTable* g_services = nullptr;
volatile int g_state = 0;
std::atomic<int> g_crashes{0};

void* bodyAlloc(size_t n) {
    return (g_services != nullptr && g_services->sdk_malloc != nullptr)
               ? g_services->sdk_malloc(n)
               : std::malloc(n);
}

void logInfo(const char* msg) {
    if (g_services != nullptr && g_services->log_write != nullptr)
        g_services->log_write(RY_LOG_INFO, msg);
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

int handlePing(const void*, void* resp_v) {
    auto* resp = static_cast<ry_http_response*>(resp_v);
    respond(resp, 200,
            "{\"msg\":\"crashdemo alive\",\"gen_crashes\":" +
                std::to_string(g_crashes.load()) + "}");
    return 0;
}

int handleCrash(const void*, void*) {
    g_crashes.fetch_add(1);
    logInfo("crashdemo: deliberate abort()");
    std::abort();  // SIGABRT —— 进程死亡，宿主检出并退避重启
    return 0;
}

int handleSegv(const void*, void*) {
    g_crashes.fetch_add(1);
    logInfo("crashdemo: deliberate null deref");
    volatile int* p = nullptr;
    *p = 42;  // SIGSEGV
    return 0;
}

int handleHang(const void*, void*) {
    logInfo("crashdemo: hanging 60s");
    std::this_thread::sleep_for(std::chrono::seconds(60));
    return RY_ERR_STATE;
}

const ry_route kRoutes[] = {
    {"GET", "/ping",  ""},
    {"GET", "/crash", ""},
    {"GET", "/segv",  ""},
    {"GET", "/hang",  ""},
};

int dispatchLocal(const char* method, const char* path,
                  const ry_http_request*, ry_http_response* resp) {
    if (std::strcmp(method, "GET") != 0) return RY_ERR_STATE;
    if (std::strcmp(path, "/ping") == 0)  return handlePing(nullptr, resp);
    if (std::strcmp(path, "/crash") == 0) { handleCrash(nullptr, nullptr); return RY_ERR_STATE; }
    if (std::strcmp(path, "/segv") == 0)  { handleSegv(nullptr, nullptr);  return RY_ERR_STATE; }
    if (std::strcmp(path, "/hang") == 0)  return handleHang(nullptr, resp);
    return RY_ERR_STATE;
}

}  // namespace

extern "C" {

RY_PLUGIN_EXPORT int plugin_load(const void* st_v, const char*) {
    const auto* st = static_cast<const ServiceTable*>(st_v);
    if (st == nullptr || st->version != RUOYI_SDK_VERSION) return -1;
    g_services = st;
    logInfo("crashdemo plugin loaded");
    return 0;
}

RY_PLUGIN_EXPORT int plugin_get_limits(char** out_json) {
    const char* s =
        "{\"declared\":{\"mem_mb\":32,\"qps\":10,\"db_pool\":0,\"tx_ms\":1000},"
        "\"observed\":{\"mem_mb\":4,\"qps\":0,\"db_pool\":0,\"tx_ms\":0},"
        "\"hard_cap\":{\"mem_mb\":128,\"qps\":50,\"db_pool\":0,\"tx_ms\":10000},"
        "\"headroom\":{\"mem_mb\":0.9,\"qps\":1.0},"
        "\"tunable\":[\"qps\"],\"readonly\":[\"mem_mb\",\"tx_ms\"]}";
    char* p = static_cast<char*>(bodyAlloc(std::strlen(s) + 1));
    if (p == nullptr) return RY_ERR_INTERNAL;
    std::memcpy(p, s, std::strlen(s) + 1);
    if (out_json != nullptr) *out_json = p;
    return 0;
}

RY_PLUGIN_EXPORT int plugin_reload(const char*, char** out_report) {
    if (out_report != nullptr) {
        const char* rep = "{\"reload_ms\":0,\"steps\":\"noop\"}";
        char* p = static_cast<char*>(bodyAlloc(std::strlen(rep) + 1));
        if (p != nullptr) { std::memcpy(p, rep, std::strlen(rep) + 1); *out_report = p; }
    }
    return RY_OK;
}

RY_PLUGIN_EXPORT int plugin_handle(const char* method, const char* path,
                                   const char*, const char*, int,
                                   char** resp, int* resp_len) {
    ry_http_response r;
    std::memset(&r, 0, sizeof(r));
    // /crash /segv 在 handler 内直接杀死进程，不会返回
    int rc = dispatchLocal(method, path, nullptr, &r);
    if (rc != 0) {
        if (r.body != nullptr && g_services->sdk_free != nullptr)
            g_services->sdk_free(r.body);
        return rc;
    }
    if (resp != nullptr) *resp = r.body;
    else if (r.body != nullptr && g_services->sdk_free != nullptr)
        g_services->sdk_free(r.body);
    if (resp_len != nullptr)
        *resp_len = r.body != nullptr ? (int)std::strlen(r.body) : 0;
    return RY_OK;
}

RY_PLUGIN_EXPORT int plugin_start(void) {
    g_state = 1;
    logInfo("crashdemo plugin started");
    return 0;
}

RY_PLUGIN_EXPORT int plugin_stop(int) { g_state = 2; return 0; }
RY_PLUGIN_EXPORT void plugin_unload(void) { g_services = nullptr; }
RY_PLUGIN_EXPORT int plugin_is_ready(void) { return g_state == 1 ? 0 : -1; }

RY_PLUGIN_EXPORT const ry_route* plugin_routes(size_t* count) {
    if (count != nullptr) *count = sizeof(kRoutes) / sizeof(kRoutes[0]);
    return kRoutes;
}

}  // extern "C"
