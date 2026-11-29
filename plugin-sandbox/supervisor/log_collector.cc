// ============================================================================
// log_collector.cc — 宿主侧日志汇聚实现（契约 P05 / L01 / L02）
// ============================================================================
#include "log_collector.h"

#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include "../common/json.h"
#include "../common/rylog.h"

namespace supervisor {

LogCollector::LogCollector(std::string log_dir) : log_dir_(std::move(log_dir)) {}

LogCollector::~LogCollector() { stop(); }

void LogCollector::addSandbox(const std::string& plugin_id, int stdout_fd,
                              int stderr_fd) {
    std::lock_guard<std::mutex> lk(mu_);
    for (int fd : {stdout_fd, stderr_fd}) {
        if (fd < 0) continue;
        int flags = ::fcntl(fd, F_GETFL);
        if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        FdEntry e;
        e.fd = fd;
        e.plugin_id = plugin_id;
        entries_.push_back(std::move(e));
    }
}

void LogCollector::removeSandbox(const std::string&) {
    // 沙箱退出后管道写端关闭，汇聚线程读到 EOF 会自动摘除并关闭读端，
    // 此处无需动作（保留接口以便将来做“立即摘除”语义）。
}

bool LogCollector::start() {
    if (thread_.joinable()) return true;
    stopping_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void LogCollector::stop() {
    if (!thread_.joinable()) return;
    stopping_ = true;
    thread_.join();
    for (auto& kv : files_) {
        if (kv.second != nullptr) std::fclose(kv.second);
    }
    files_.clear();
}

FILE* LogCollector::fileFor(const std::string& plugin_id) {
    auto it = files_.find(plugin_id);
    if (it != files_.end()) return it->second;
    // P05：{log_dir}/plugin.{id}.jsonl（默认 /var/log/ruoyi）
    std::string path = log_dir_ + "/plugin." + plugin_id + ".jsonl";
    FILE* f = std::fopen(path.c_str(), "a");
    if (f == nullptr) {
        std::fprintf(stderr,
                     "[host] WARN 无法打开 %s: %s（该插件日志改写到 stderr；"
                     "root 运行或先建目录可解决）\n",
                     path.c_str(), std::strerror(errno));
    }
    files_[plugin_id] = f;
    return f;
}

void LogCollector::emitLine(const std::string& plugin_id, const std::string& line) {
    if (line.empty()) return;
    FILE* out = fileFor(plugin_id);
    if (out == nullptr) out = stderr;

    // 沙箱侧已经输出 JSONL（rylog::emit）→ 补前缀、保证字段齐全；
    // 裸文本（插件直接 printf）→ 包成 INFO 级 JSON。
    ryjson::Value v;
    if (ryjson::parse(line, v) && v.isObject()) {
        std::string msg = v.find("msg") != nullptr ? v.find("msg")->getString() : line;
        v.set("msg", ryjson::Value::makeString("[plugin:" + plugin_id + "] " + msg));
        if (v.find("plugin_id") == nullptr) {
            v.set("plugin_id", ryjson::Value::makeString(plugin_id));
        }
        if (v.find("timestamp") == nullptr) {
            v.set("timestamp", ryjson::Value::makeString(rylog::timestampIso8601()));
        }
        if (v.find("level") == nullptr) {
            v.set("level", ryjson::Value::makeString("INFO"));
        }
        if (v.find("trace_id") == nullptr) {
            v.set("trace_id", ryjson::Value::makeString(""));
        }
        std::string s = ryjson::dump(v);
        std::fwrite(s.data(), 1, s.size(), out);
        std::fputc('\n', out);
    } else {
        rylog::emit(out, "INFO", plugin_id, "", "[plugin:" + plugin_id + "] " + line);
    }
    std::fflush(out);
}

void LogCollector::drainFd(FdEntry& e) {
    char buf[4096];
    while (true) {
        ssize_t n = ::read(e.fd, buf, sizeof(buf));
        if (n > 0) {
            e.buf.append(buf, static_cast<size_t>(n));
            size_t pos;
            while ((pos = e.buf.find('\n')) != std::string::npos) {
                std::string line = e.buf.substr(0, pos);
                e.buf.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                emitLine(e.plugin_id, line);
            }
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n < 0 && errno == EINTR) continue;
        // EOF 或错误：冲刷残行并摘除
        if (!e.buf.empty()) {
            emitLine(e.plugin_id, e.buf);
            e.buf.clear();
        }
        ::close(e.fd);
        e.fd = -1;
        return;
    }
}

void LogCollector::run() {
    while (!stopping_) {
        std::vector<std::pair<int, size_t>> watch;  // fd → entries_ 下标
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (size_t i = 0; i < entries_.size(); ++i) {
                if (entries_[i].fd >= 0) watch.emplace_back(entries_[i].fd, i);
            }
        }
        if (watch.empty()) {
            struct timespec ts = {0, 200 * 1000 * 1000};
            nanosleep(&ts, nullptr);
            continue;
        }
        std::vector<struct pollfd> pfds(watch.size());
        for (size_t i = 0; i < watch.size(); ++i) {
            pfds[i].fd = watch[i].first;
            pfds[i].events = POLLIN;
            pfds[i].revents = 0;
        }
        int rc = ::poll(pfds.data(), pfds.size(), 300);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        bool any_eof = false;
        if (rc > 0) {
            std::lock_guard<std::mutex> lk(mu_);
            for (size_t i = 0; i < pfds.size(); ++i) {
                if (pfds[i].revents == 0) continue;
                size_t idx = watch[i].second;
                if (idx < entries_.size() && entries_[idx].fd == pfds[i].fd) {
                    drainFd(entries_[idx]);
                    if (entries_[idx].fd < 0) any_eof = true;
                }
            }
        }
        if (any_eof) {
            std::lock_guard<std::mutex> lk(mu_);
            entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                          [](const FdEntry& e) { return e.fd < 0; }),
                           entries_.end());
        }
    }
    // 收尾：关闭残余 fd
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& e : entries_) {
        if (e.fd >= 0) ::close(e.fd);
    }
    entries_.clear();
}

}  // namespace supervisor
