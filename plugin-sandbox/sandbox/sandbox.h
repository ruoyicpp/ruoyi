// ============================================================================
// sandbox.h — 沙箱角色入口（契约 P01 的 __sandbox 分支）
//
// 进程结构（满足 W01 只用 posix_spawn + S01 独立 PID 空间）：
//   gen1（宿主直接 spawn 的子进程）
//     └─ unshare(NEWPID|NEWNS|NEWNET|NEWUTS)
//     └─ posix_spawn gen2（新 PID 空间中的 PID 1，真正的沙箱服务进程）
//   gen2：netns 配置 → 隔离闸门（A04 顺序）→ bind(0) → fd3 回传端口
//         → dlopen 插件 → 单线程 HTTP 服务（只认 X-Sandbox-Token）
// ============================================================================
#pragma once

namespace sandbox {

// 沙箱角色主入口。argv[1]=="__sandbox" 时由 main 第一行分派进来（P01）。
// 返回值即进程退出码。
int runSandbox();

}  // namespace sandbox
