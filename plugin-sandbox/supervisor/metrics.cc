// ============================================================================
// metrics.cc — Prometheus 指标实现（契约 J01-J03）
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "metrics.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace supervisor {

Metrics& Metrics::instance() {
    static Metrics m;
    return m;
}

void Metrics::incCounter(const std::string& name, const std::string& labels) {
    std::lock_guard<std::mutex> lk(mu_);
    counters_[name + "|" + labels].value += 1;
}

void Metrics::addGauge(const std::string& name, const std::string& labels,
                       double v) {
    std::lock_guard<std::mutex> lk(mu_);
    gauges_[name + "|" + labels].value = v;
}

void Metrics::observeDuration(const std::string& name,
                              const std::string& labels, double ms) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& s = summaries_[name + "|" + labels];
    s.count += 1;
    s.sum += ms;
    s.samples.push_back(ms);
    if (s.samples.size() > 1024) s.samples.pop_front();  // J02 滑动窗口
}

namespace {

// key = "name|{labels}" → 拆出 name 与 labels（labels 已含 {} 或为空）
void splitKey(const std::string& key, std::string& name, std::string& labels) {
    size_t bar = key.find('|');
    if (bar == std::string::npos) {
        name = key;
        labels.clear();
    } else {
        name = key.substr(0, bar);
        labels = key.substr(bar + 1);
    }
}

// labels("{a=\"b\"}" 或 "") 中注入 quantile="q"，返回完整 label 串
double quantileOf(std::deque<double> samples, double q) {
    if (samples.empty()) return 0;
    std::sort(samples.begin(), samples.end());
    size_t idx = static_cast<size_t>(q * (samples.size() - 1) + 0.5);
    return samples[idx];
}

std::string withQuantile(const std::string& labels, const char* q) {
    if (labels.empty()) return std::string("{quantile=\"") + q + "\"}";
    // labels 形如 {plugin_id="x"} → 插到 } 前
    return labels.substr(0, labels.size() - 1) + ",quantile=\"" + q + "\"}";
}

}  // namespace

std::map<std::string, double> Metrics::countersSnapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::map<std::string, double> out;
    for (const auto& kv : counters_) out[kv.first] = kv.second.value;
    return out;
}

std::string Metrics::render() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::string out;
    char buf[512];
    for (const auto& kv : counters_) {
        std::string name, labels;
        splitKey(kv.first, name, labels);
        std::snprintf(buf, sizeof(buf), "%s%s %lld\n", name.c_str(),
                      labels.c_str(), static_cast<long long>(kv.second.value));
        out += buf;
    }
    for (const auto& kv : gauges_) {
        std::string name, labels;
        splitKey(kv.first, name, labels);
        std::snprintf(buf, sizeof(buf), "%s%s %g\n", name.c_str(),
                      labels.c_str(), kv.second.value);
        out += buf;
    }
    for (const auto& kv : summaries_) {
        const auto& s = kv.second;
        std::string name, labels;
        splitKey(kv.first, name, labels);
        // Prometheus summary 约定：name_count / name_sum / name{quantile}
        std::snprintf(buf, sizeof(buf), "%s_count%s %lld\n", name.c_str(),
                      labels.c_str(), static_cast<long long>(s.count));
        out += buf;
        std::snprintf(buf, sizeof(buf), "%s_sum%s %.3f\n", name.c_str(),
                      labels.c_str(), s.sum);
        out += buf;
        // J02 quantile：p50/p95/p99（滑动窗口 1024 样本）
        for (const char* q : {"0.5", "0.95", "0.99"}) {
            double v = quantileOf(s.samples, std::strtod(q, nullptr));
            std::string ql = withQuantile(labels, q);
            std::snprintf(buf, sizeof(buf), "%s%s %.3f\n", name.c_str(),
                          ql.c_str(), v);
            out += buf;
        }
    }
    return out;
}

void metricSandboxSpawn(const std::string& status) {
    Metrics::instance().incCounter("host_spawn_total",
                                   "{status=\"" + status + "\"}");
}
void metricSandboxActive(int n) {
    Metrics::instance().addGauge("host_sandboxes_active", "", n);
}
void metricSandboxCrash(const std::string& plugin_id) {
    Metrics::instance().incCounter(
        "plugin_crashes_total", "{plugin_id=\"" + plugin_id + "\"}");
}
void metricPluginRequest(const std::string& plugin_id, int status,
                         double duration_ms) {
    Metrics& m = Metrics::instance();
    std::string lbl = "{plugin_id=\"" + plugin_id + "\",status=\"" +
                      std::to_string(status) + "\"}";
    m.incCounter("plugin_requests_total", lbl);
    m.observeDuration("plugin_request_duration_ms",
                      "{plugin_id=\"" + plugin_id + "\"}", duration_ms);
}
void metricSetTier(int tier) {
    Metrics::instance().addGauge("host_tier_current", "", tier);
}

}  // namespace supervisor
