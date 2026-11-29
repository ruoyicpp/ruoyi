// ============================================================================
// ruoyi_sandbox.h — 插件沙箱静态库公共 API（供主程序 ruoyi-cpp 链接使用）
//
// 设计：单二进制多角色（契约 P01）。本库编译进主程序后：
//   · 主程序以 __sandbox 参数被自己 posix_spawn 时 → 走 runSandbox()
//   · 正常启动时 → 主程序（Drogon 宿主）使用 SandboxManager 管理插件，
//     并在自己的路由里调用 forwardToPlugin() 把已鉴权请求转发进沙箱
//
// 职责边界（重要）：
//   · JWT 验签 / RBAC 权限 由主程序现有体系负责（K01/K02），本库不重复实现
//   · 本库只负责：沙箱角色运行、沙箱进程生命周期、K03 的“转发”动作
//
// 平台：仅 Linux（Namespace/seccomp/Landlock 内核特性）。
//        所有符号都应放在 __linux__ 条件编译内使用。
// ============================================================================
#pragma once

#ifdef __linux__

#include <string>

#include "supervisor/log_collector.h"
#include "supervisor/sandbox_manager.h"

namespace ruoyi_sandbox {

// ---------------------------------------------------------------------------
// 沙箱角色入口（契约 P01 的 __sandbox 分支）
// 主程序 main() 第一行：
//   if (argc > 1 && strcmp(argv[1], "__sandbox") == 0)
//       return ruoyi_sandbox::runSandbox();
// 返回值即进程退出码。
// ---------------------------------------------------------------------------
int runSandbox();

// ---------------------------------------------------------------------------
// K03 转发结果
// ---------------------------------------------------------------------------
struct ForwardResult {
    int status = 503;                                   // HTTP 状态码
    std::string body;                                   // 响应体
    std::string content_type = "application/json; charset=utf-8";
};

// ---------------------------------------------------------------------------
// 把一个【已通过主程序鉴权】的请求转发到指定插件的沙箱（契约 K03）。
//
// 参数：
//   mgr        宿主侧沙箱管理器（用于查 Running 实例的 port/token）
//   plugin_id  目标插件 ID（/api/plugin/{id}/...）
//   method     HTTP 方法
//   path       转发到沙箱的相对路径（如 "/echo"，须以 '/' 开头）
//   query      查询串（不含 '?'），可为空
//   body       请求体，可为空
//   content_type 原始请求 Content-Type（透传给沙箱），空则按 application/json
//   uid/roles/dept  主程序鉴权得到的身份，注入 X-Ruoyi-* 头
//   trace_id   链路追踪 ID，空则自动生成
//
// 返回：
//   200/4xx/5xx  沙箱返回的状态（或网关侧错误 503/502/504）
//
// 说明：原始 Authorization(JWT) 绝不转发（K03/A03/W03）；
//       注入 X-Sandbox-Token 由本函数从 mgr 取对应实例的 token 完成。
// ---------------------------------------------------------------------------
ForwardResult forwardToPlugin(supervisor::SandboxManager& mgr,
                              const std::string& plugin_id,
                              const std::string& method, const std::string& path,
                              const std::string& query, const std::string& body,
                              const std::string& content_type,
                              const std::string& uid, const std::string& roles,
                              const std::string& dept, std::string trace_id);

}  // namespace ruoyi_sandbox

#endif  // __linux__
