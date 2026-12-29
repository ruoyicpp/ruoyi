// ============================================================================
// install_gate.h — 插件安装门禁（契约 G01-G05）
//
// 在 spawn 之前对插件包做五道检查，全部通过才允许进入 Starting：
//   G1  manifest.sig = HMAC-SHA256(secret, manifest 原始字节)，并强制
//       package_integrity v1 绑定 SO/可选 schema.json SHA256；缺失/变更 → 5001
//   G2  依赖环检测：manifest.requires[] 拓扑排序，有环 → 5002 + 依赖链
//   G3  ABI 版本匹配：manifest.abi_version/sdk_version/schema_version
//       必须与 ABI_VERSION/SDK_VERSION/plugin.schema.json 一致 → 5003
//   G4  资源声明：max_memory≤512MB / max_cpu≤60s / pool_size≤2 /
//       table_count≤8 → 5004
//   G5  数据面：包内禁止 db.conf/硬编码 DSN；schema.sql 表名必须
//       plugin_{id}_* 前缀；禁止 DROP/TRUNCATE/GRANT/COPY → 5103
//
// manifest.json 缺失时返回 kNoManifest（由调用方决定是否放行——
// 契约上安装包必须带 manifest，缺失视为违约）。
// ============================================================================
#pragma once

#include <string>
#include <vector>

namespace supervisor {

enum class GateResult {
    kPass,        // 五道门禁全过
    kNoManifest,  // 包目录无 manifest.json
    kFail,        // 任一门禁失败（err 含错误码与原因）
};

// so_path：插件 .so 路径；manifest.json/.sig/schema.json 与其同目录。
// secret：宿主 sandbox_secret（G1 验签密钥）。
// plugin_ids_in_system：当前已注册插件 id 集合（G2 依赖解析用）。
// warnings（可空）：§5.5 老包兼容推断产生的 WARN（黄条），不阻断安装。
GateResult checkInstallPackage(const std::string& so_path,
                               const std::string& secret,
                               const std::vector<std::string>& plugin_ids_in_system,
                               std::string& err,
                               std::vector<std::string>* warnings = nullptr);

}  // namespace supervisor
