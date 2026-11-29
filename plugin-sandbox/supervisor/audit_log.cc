// ============================================================================
// audit_log.cc — 审计日志落盘实现（契约 J04/J05）
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "audit_log.h"

#include <sys/stat.h>

#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

#include "../common/json.h"

namespace supervisor {
namespace {

std::mutex g_mu;
std::string g_dir;
std::string g_today;  // 当前打开的文件日期后缀
FILE* g_fp = nullptr;

std::string todaySuffix() {
    std::time_t t = std::time(nullptr);
    std::tm tmv;
    localtime_r(&t, &tmv);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d", tmv.tm_year + 1900,
                  tmv.tm_mon + 1, tmv.tm_mday);
    return buf;
}

void ensureFile() {
    std::string day = todaySuffix();
    if (g_fp != nullptr && day == g_today) return;
    if (g_fp != nullptr) {
        std::fclose(g_fp);
        g_fp = nullptr;
    }
    ::mkdir(g_dir.c_str(), 0755);
    std::string path = g_dir + "/audit-" + day + ".jsonl";
    g_fp = std::fopen(path.c_str(), "a");
    g_today = day;
}

std::string isoNow() {
    std::time_t t = std::time(nullptr);
    std::tm tmv;
    localtime_r(&t, &tmv);
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    return buf;
}

void writeLine(const ryjson::Value& v) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_dir.empty()) return;
    ensureFile();
    if (g_fp == nullptr) return;
    std::string line = ryjson::dump(v);
    std::fwrite(line.data(), 1, line.size(), g_fp);
    std::fputc('\n', g_fp);
    std::fflush(g_fp);
}

}  // namespace

void auditInit(const std::string& dir) { g_dir = dir; }

void auditWrite(const std::string& plugin_id, const std::string& trace_id,
                const std::string& method, const std::string& path,
                int status, long duration_ms, int db_queries) {
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("timestamp", ryjson::Value::makeString(isoNow()));
    v.set("plugin_id", ryjson::Value::makeString(plugin_id));
    v.set("trace_id", ryjson::Value::makeString(trace_id));
    v.set("method", ryjson::Value::makeString(method));
    v.set("path", ryjson::Value::makeString(path));
    v.set("status", ryjson::Value::makeNumber(status));
    v.set("duration_ms", ryjson::Value::makeNumber(duration_ms));
    v.set("db_queries", ryjson::Value::makeNumber(db_queries));
    writeLine(v);
}

void auditStateTransition(const std::string& plugin_id, long gen,
                          const std::string& from, const std::string& to) {
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("timestamp", ryjson::Value::makeString(isoNow()));
    v.set("plugin_id", ryjson::Value::makeString(plugin_id));
    v.set("event", ryjson::Value::makeString("state_transition"));
    v.set("gen", ryjson::Value::makeNumber(gen));
    v.set("from", ryjson::Value::makeString(from));
    v.set("to", ryjson::Value::makeString(to));
    writeLine(v);
}

}  // namespace supervisor
