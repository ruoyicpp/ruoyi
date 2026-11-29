// ============================================================================
// log_collector.h — 宿主侧日志汇聚（契约 P05 / L01 / L02）
//
// 读沙箱 stdout/stderr 管道 → 加 [plugin:{id}] 前缀 → 写
// {log_dir}/plugin.{id}.jsonl（默认 /var/log/ruoyi，契约 P05）。
// 单个汇聚线程 poll 所有管道；沙箱退出后管道 EOF 自动摘除。
// ============================================================================
#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace supervisor {

class LogCollector {
public:
    explicit LogCollector(std::string log_dir);
    ~LogCollector();

    // 注册一个沙箱的两条管道（宿主端读端）。线程安全。
    void addSandbox(const std::string& plugin_id, int stdout_fd, int stderr_fd);

    // 沙箱退出后调用：仅做标记，实际摘除由汇聚线程在 EOF 时完成。
    void removeSandbox(const std::string& plugin_id);

    bool start();
    void stop();  // 幂等

private:
    struct FdEntry {
        int fd = -1;
        std::string plugin_id;
        std::string buf;  // 行缓冲
    };

    void run();
    void drainFd(FdEntry& e);
    void emitLine(const std::string& plugin_id, const std::string& line);
    FILE* fileFor(const std::string& plugin_id);

    std::string log_dir_;
    std::mutex mu_;
    std::vector<FdEntry> entries_;
    std::map<std::string, FILE*> files_;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

}  // namespace supervisor
