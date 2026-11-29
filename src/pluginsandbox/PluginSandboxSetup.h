// ============================================================================
// PluginSandboxSetup.h — 插件沙箱与 Drogon 宿主的接线（仅 Linux）
//
// 职责（契约 K03 的宿主侧落点）：
//   · init(ctx)          读取配置、扫描插件、初始化代理与后台操作队列；不自启插件
//   · registerRoutes(ctx) 注册 /api/plugin/{id}/{...} 转发路由
//                        （JWT 鉴权用主程序现有 TokenService，权限走 K02 闸门）
//   · shutdown()         优雅收口（P06：SIGHUP → 1s → SIGKILL）
//
// 说明：本文件是“主程序如何使用 ruoyi_sandbox 静态库”的唯一接线点。
//       沙箱系统本体在 plugin-sandbox/（libruoyi_sandbox.a）。
// ============================================================================
#pragma once

#ifdef RUOYI_PLUGIN_SANDBOX

#include "main/main/AppBootstrap.h"  // AppContext / ConfigLoader / Drogon / TokenService

namespace pluginsandbox {

/// 读取配置并初始化目录、代理及操作队列；插件由管理 API 显式启动。
void init(AppContext& ctx);

/// 注册 /api/plugin/{id}/{...} 转发路由（路由注册阶段调用）
void registerRoutes(AppContext& ctx);

/// G6：routes[] perm → sys_menu 预注册。由 StartupAdvice 回调在
/// DatabaseInit::run() 完成后调用，不是在注册回调后立即调用。
void registerPerms();

/// 退出清理（shutdownCleanup 阶段调用）
void shutdown();

/// ruoyi-ctl 带外运维子命令（规范 §4 / W11）。
/// main() 在宿主初始化之前分派：`ruoyi-cpp ctl so restart foo --yes`
/// argv 已剥掉 "ctl"（argc/argv 从子命令名开始）。返回进程退出码。
int runCtl(int argc, char* argv[]);

}  // namespace pluginsandbox

#endif  // RUOYI_PLUGIN_SANDBOX
