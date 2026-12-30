#pragma once
// =============================================================
// DbMetricsHook.h — 全局 DB 指标/慢查询钩子
// 避免循环依赖：DatabaseService 不直接 include MetricsCollector，
// main.cc 启动时绑定到 MetricsCollector::onDbQuery / SlowLogQueue::push。
// 必须在四后端分发之外定义，所有后端（libpq/MySQL/PG-driver/SOCI）共用。
// =============================================================
#include <functional>
#include <string>

namespace DbMetricsHook {
    using Fn = std::function<void(long ms, bool ok, bool isWrite)>;
    inline Fn hook;
    inline void notify(long ms, bool ok, bool isWrite) {
        if (hook) {
            try { hook(ms, ok, isWrite); } catch (...) {}
        }
    }
    // 慢查询钩子（携带 SQL 文本）：main.cc 绑定到 SlowLogQueue::push
    // 注意：在 DatabaseService::mutex_ 内执行，回调必须 O(1) 不写库
    using SlowFn = std::function<void(const char* op, const std::string& sql, long ms)>;
    inline SlowFn slowHook;
    inline void notifySlow(const char* op, const std::string& sql, long ms) {
        if (slowHook) {
            try { slowHook(op, sql, ms); } catch (...) {}
        }
    }
}
