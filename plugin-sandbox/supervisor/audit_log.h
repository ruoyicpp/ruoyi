// ============================================================================
// audit_log.h — 审计日志落盘（契约 J04/J05）
//
// J05 字段：timestamp, plugin_id, trace_id, method, path, status,
//           duration_ms, db_queries
// J04 保留 180 天：按日期分文件 audit-YYYYMMDD.jsonl，
//     由 logrotate/运维清理（>180 天删除），代码不主动删。
// ============================================================================
#pragma once

#include <ctime>
#include <string>

namespace supervisor {

// 审计目录（宿主启动时创建一次，如 /var/log/ruoyi/audit）
void auditInit(const std::string& dir);

// 追加一条审计 JSONL（线程安全：内部静态锁）
void auditWrite(const std::string& plugin_id, const std::string& trace_id,
                const std::string& method, const std::string& path,
                int status, long duration_ms, int db_queries = 0);

// 状态迁移审计（V02 完整版落点）
void auditStateTransition(const std::string& plugin_id, long gen,
                          const std::string& from, const std::string& to);

}  // namespace supervisor
