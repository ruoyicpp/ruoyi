// ============================================================================
// rylog.h — JSON Lines 结构化日志（契约 L01/L02）
// 每行一个完整 JSON 对象，字段：timestamp, level, plugin_id, trace_id, msg
// 沙箱侧写到 stdout（由宿主 LogCollector 经管道汇聚，契约 P05）。
// ============================================================================
#pragma once

#include <sys/time.h>
#include <time.h>

#include <cstdio>
#include <string>

#include "json.h"

namespace rylog {

inline std::string timestampIso8601() {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    struct tm tmv;
    localtime_r(&tv.tv_sec, &tmv);
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03d",
                  tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                  static_cast<int>(tv.tv_usec / 1000));
    return buf;
}

// 输出一条 JSONL 日志到 out（调用方保证 out 有效）。
// 多线程安全依赖调用方：沙箱单线程；宿主侧各自串行调用。
inline void emit(FILE* out, const char* level, const std::string& plugin_id,
                 const std::string& trace_id, const std::string& msg) {
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("timestamp", ryjson::Value::makeString(timestampIso8601()));
    v.set("level", ryjson::Value::makeString(level));
    v.set("plugin_id", ryjson::Value::makeString(plugin_id));
    v.set("trace_id", ryjson::Value::makeString(trace_id));
    v.set("msg", ryjson::Value::makeString(msg));
    std::string line = ryjson::dump(v);
    std::fwrite(line.data(), 1, line.size(), out);
    std::fputc('\n', out);
    std::fflush(out);
}

}  // namespace rylog
