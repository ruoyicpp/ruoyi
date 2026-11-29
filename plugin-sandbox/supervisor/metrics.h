// ============================================================================
// metrics.h — Prometheus 指标（契约 J01-J03，最小实现）
//
// J01 :9090 独立端口为完整版；本轮先提供 registry + 文本渲染，
//      由宿主侧 /api/plugin-sandbox/metrics 暴露（admin）。
// J02 插件级：requests_total / request_duration_ms(count+sum) /
//      crashes_total / inflight / db_query_duration_ms(占位)
// J03 宿主级：sandboxes_active / spawn_total / tier_current /
//      db_conn_pool_usage(占位)
// ============================================================================
#pragma once

#include <deque>
#include <map>
#include <mutex>
#include <string>

namespace supervisor {

class Metrics {
public:
    static Metrics& instance();

    void incCounter(const std::string& name, const std::string& labels);
    void addGauge(const std::string& name, const std::string& labels, double v);
    void observeDuration(const std::string& name, const std::string& labels,
                         double ms);

    // J01：Prometheus text exposition 格式
    std::string render() const;

    // J08-J10 告警评估用：counter 当前值快照（key = "name|{labels}"）
    std::map<std::string, double> countersSnapshot() const;

private:
    Metrics() = default;
    struct Counter {
        double value = 0;
    };
    struct Gauge {
        double value = 0;
    };
    struct Summary {
        double count = 0;
        double sum = 0;
        // J02 quantile：滑动窗口最近 1024 个样本，render 时算 p50/p95/p99
        std::deque<double> samples;
    };
    mutable std::mutex mu_;
    std::map<std::string, Counter> counters_;
    std::map<std::string, Gauge> gauges_;
    std::map<std::string, Summary> summaries_;
};

// ---- 宿主侧便捷封装（SandboxManager / forwardToPlugin 调用）----
void metricSandboxSpawn(const std::string& status);          // host_spawn_total
void metricSandboxActive(int n);                             // host_sandboxes_active
void metricSandboxCrash(const std::string& plugin_id);       // plugin_crashes_total
void metricPluginRequest(const std::string& plugin_id, int status,
                         double duration_ms);                // J02 两项
void metricSetTier(int tier);                                // host_tier_current

}  // namespace supervisor
