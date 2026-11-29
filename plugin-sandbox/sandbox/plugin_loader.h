// ============================================================================
// plugin_loader.h — 沙箱内插件加载器（契约 W02：dlopen 只允许发生在沙箱子进程）
//
// 职责（规范 §2 ABI v1.2）：
//   · dlopen 插件 .so（RTLD_NOW|RTLD_LOCAL）
//   · dlsym 七个 OPS：plugin_load(st,manifest)/plugin_start/plugin_stop/
//     plugin_unload/plugin_is_ready/plugin_get_limits/plugin_reload
//     + 业务面 plugin_routes
//   · 注入 ServiceTable（A02），管理生命周期调用顺序
//   · 运行期按 method+path 分发请求到插件路由
// ============================================================================
#pragma once

#include <string>
#include <vector>

#include "../abi/plugin_abi.h"
#include "../abi/plugin_sdk.h"

namespace sandbox {

struct DispatchResult {
    bool matched = false;      // 是否命中路由
    int status = 200;          // handler 返回的 HTTP 状态
    std::string body;
    std::string content_type;
};

class PluginLoader {
public:
    ~PluginLoader();

    // 完整启动序列：dlopen → dlsym → ServiceTable 装配 → plugin_load → plugin_start
    // manifest_json 透传给 plugin_load（可为 nullptr）。
    // 任一步失败返回 false，err 说明原因（宿主记 1xxx/2xxx 错误）。
    bool start(const std::string& so_path, const std::string& plugin_id,
               const std::string& manifest_json, std::string& err);

    // 优雅/强制停止并卸载（A01-d/e）。force: 0=优雅 1=强制
    void stopAndUnload(int force);

    bool ready() const;                 // plugin_is_ready() == 0
    long gen() const { return gen_; }
    void setGen(long g) { gen_ = g; }

    // ⑥ 阈值声明（规范 §2⑥）：返回插件自述 limits JSON（空串=无）
    std::string getLimitsJson();

    // ⑦ 远程重启（热）：reason 枚举见规范 §2；返回插件自述 report（可空）
    int reload(const char* reason, std::string* out_report);

    // 按 method+path 精确匹配路由并调用 handler。
    DispatchResult dispatch(const std::string& method, const std::string& path,
                            const ry_http_request& req);

private:
    void* handle_ = nullptr;
    std::string plugin_id_;
    long gen_ = 0;
    bool started_ = false;

    // OPS 符号（规范 §2，七个 + 路由表）
    int  (*fn_load_)(const void*, const char*) = nullptr;
    int  (*fn_start_)(void) = nullptr;
    int  (*fn_stop_)(int) = nullptr;
    void (*fn_unload_)(void) = nullptr;
    int  (*fn_is_ready_)(void) = nullptr;
    int  (*fn_get_limits_)(char**) = nullptr;
    int  (*fn_reload_)(const char*, char**) = nullptr;
    int  (*fn_handle_)(const char*, const char*, const char*, const char*,
                       int, char**, int*) = nullptr;
    const ry_route* (*fn_routes_)(size_t*) = nullptr;

    ServiceTable services_{};
    std::vector<ry_route> routes_;
};

}  // namespace sandbox
