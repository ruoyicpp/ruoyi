// ============================================================================
// cache_proxy.cc — 宿主侧缓存代理实现
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "cache_proxy.h"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>

#include "../common/db_proto.h"
#include "../common/json.h"
#include "../common/netutil.h"

namespace supervisor {

namespace {

ryjson::Value errResp(int id, const std::string& msg) {
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("ok", ryjson::Value::makeBool(false));
    v.set("id", ryjson::Value::makeNumber(id));
    v.set("msg", ryjson::Value::makeString(msg));
    return v;
}

ryjson::Value okResp(int id) {
    ryjson::Value v = ryjson::Value::makeObject();
    v.set("ok", ryjson::Value::makeBool(true));
    v.set("id", ryjson::Value::makeNumber(id));
    return v;
}

}  // namespace

CacheProxy::~CacheProxy() { stop(); }

long long CacheProxy::nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void CacheProxy::addClient(int fd, const std::string& plugin_id) {
    std::lock_guard<std::mutex> lk(mu_);
    Client c;
    c.fd = fd;
    c.plugin_id = plugin_id;
    clients_[plugin_id] = std::move(c);
}

void CacheProxy::removeClient(const std::string& plugin_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = clients_.find(plugin_id);
    if (it == clients_.end()) return;
    if (it->second.fd >= 0) ::close(it->second.fd);
    clients_.erase(it);
    store_.erase(plugin_id);  // 插件卸载即清其缓存（命名空间随插件消亡）
}

void CacheProxy::start() {
    if (run_.exchange(true)) return;
    th_ = std::thread([this] { loop(); });
}

void CacheProxy::stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& kv : clients_)
        if (kv.second.fd >= 0) ::close(kv.second.fd);
    clients_.clear();
    store_.clear();
}

void CacheProxy::loop() {
    while (run_) {
        std::vector<pollfd> pfds;
        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& kv : clients_) {
                if (kv.second.fd >= 0) {
                    pfds.push_back({kv.second.fd, POLLIN, 0});
                    ids.push_back(kv.first);
                }
            }
        }
        if (pfds.empty()) {
            struct timespec ts = {0, 200 * 1000 * 1000};
            nanosleep(&ts, nullptr);
            continue;
        }
        int n = ::poll(pfds.data(), pfds.size(), 200);
        if (n <= 0) continue;
        for (size_t i = 0; i < pfds.size(); ++i) {
            if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            Client* c = nullptr;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = clients_.find(ids[i]);
                if (it != clients_.end()) c = &it->second;
            }
            if (c == nullptr) continue;
            if (pfds[i].revents & (POLLHUP | POLLERR) &&
                !(pfds[i].revents & POLLIN)) {
                removeClient(c->plugin_id);
                continue;
            }
            serveOne(*c);
        }
    }
}

void CacheProxy::serveOne(Client& c) {
    char buf[16384];
    ssize_t n = ::recv(c.fd, buf, sizeof(buf), 0);
    if (n <= 0) {
        removeClient(c.plugin_id);
        return;
    }
    c.rbuf.append(buf, static_cast<size_t>(n));
    std::string frame;
    while (dbproto::takeFrame(c.rbuf, frame)) {
        std::string resp = handleRequest(c, frame);
        if (!resp.empty()) {
            std::string pkt = dbproto::encodeFrame(resp);
            if (rynet::writeFully(c.fd, pkt.data(), pkt.size()) != 0) {
                removeClient(c.plugin_id);
                return;
            }
        }
    }
}

std::string CacheProxy::handleRequest(Client& c, const std::string& req_json) {
    ryjson::Value req;
    if (!ryjson::parse(req_json, req) || !req.isObject()) {
        return ryjson::dump(errResp(0, "bad request frame"));
    }
    int id = req.find("id") ? req.find("id")->getInt(0) : 0;
    std::string op = req.find("op") ? req.find("op")->getString() : "";
    auto* keyv = req.find("key");
    std::string key = keyv ? keyv->getString() : "";
    if (key.empty() || key.size() > 256 || key.find("..") != std::string::npos)
        return ryjson::dump(errResp(id, "invalid cache key"));

    std::lock_guard<std::mutex> lk(mu_);
    auto& bucket = store_[c.plugin_id];

    if (op == "get") {
        auto it = bucket.find(key);
        if (it == bucket.end()) {
            ryjson::Value v = okResp(id);
            v.set("hit", ryjson::Value::makeBool(false));
            return ryjson::dump(v);
        }
        if (it->second.expire_ms != 0 && nowMs() > it->second.expire_ms) {
            bucket.erase(it);  // 惰性过期
            ryjson::Value v = okResp(id);
            v.set("hit", ryjson::Value::makeBool(false));
            return ryjson::dump(v);
        }
        ryjson::Value v = okResp(id);
        v.set("hit", ryjson::Value::makeBool(true));
        v.set("val", ryjson::Value::makeString(it->second.val));
        return ryjson::dump(v);
    }
    if (op == "set") {
        auto* vv = req.find("val");
        if (vv == nullptr) return ryjson::dump(errResp(id, "missing val"));
        Entry e;
        e.val = vv->getString();
        if (e.val.size() > 64 * 1024)
            return ryjson::dump(errResp(id, "value too large (>64KB)"));
        if (auto* tv = req.find("ttl"); tv != nullptr) {
            long long ttl = tv->getInt(0);
            if (ttl > 0) e.expire_ms = nowMs() + ttl * 1000;
        }
        bucket[key] = std::move(e);
        return ryjson::dump(okResp(id));
    }
    if (op == "del") {
        bucket.erase(key);
        return ryjson::dump(okResp(id));
    }
    return ryjson::dump(errResp(id, "unknown op: " + op));
}

}  // namespace supervisor
