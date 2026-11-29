// ============================================================================
// cache_proxy.h — 宿主侧缓存代理（规范 §2 cache_get/set/del 执行层）
//
// 设计：
//   · 每插件一条 unix socket（socketpair），收沙箱 cache_* 请求帧
//     （复用 common/db_proto.h 的 RYDB 帧格式——纯长度前缀 JSON，与具体
//     服务无关）
//   · 存储：宿主进程内 unordered_map，key 强制前缀 cache:{plugin_id}:*
//     （规范：跨插件看不见；插件侧只传裸 key，前缀由宿主加）
//   · TTL：cache_set 的 ttl_sec 到期惰性清除；get miss 返回 ok+null
//   · v1 用进程内存（重启即失）；接 Redis 是后续增强，接口已隔离
// ============================================================================
#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace supervisor {

class CacheProxy {
public:
    CacheProxy() = default;
    ~CacheProxy();

    void addClient(int fd, const std::string& plugin_id);
    void removeClient(const std::string& plugin_id);

    void start();
    void stop();

private:
    struct Entry {
        std::string val;
        long long expire_ms = 0;  // 0=永不过期
    };
    struct Client {
        int fd = -1;
        std::string plugin_id;
        std::string rbuf;
    };

    void loop();
    void serveOne(Client& c);
    std::string handleRequest(Client& c, const std::string& req_json);
    static long long nowMs();

    std::mutex mu_;
    std::map<std::string, Client> clients_;
    // 存储按插件分桶：plugin_id → (key → Entry)
    std::unordered_map<std::string,
                       std::unordered_map<std::string, Entry>> store_;
    std::atomic<bool> run_{false};
    std::thread th_;
};

}  // namespace supervisor
