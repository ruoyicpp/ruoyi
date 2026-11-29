// ============================================================================
// connect_proxy.h — X04 connect 目标强校验（SECCOMP_USER_NOTIF 应答端）
//
// 沙箱内 seccomp 把 connect(2) 打成 SECCOMP_RET_USER_NOTIF：
//   沙箱侧拿到 notify fd → SCM_RIGHTS 经 fd3 移交宿主 → 本类逐条应答。
//
// 应答语义（struct seccomp_notif_resp）：
//   放行：error=0, flags=SECCOMP_USER_NOTIF_FLAG_CONTINUE（内核继续执行）
//   拒绝：error=-ECONNREFUSED（connect 返回 -1/ECONNREFUSED）+ 审计
//
// 校验内容：process_vm_readv 读子进程 sockaddr → AF_INET 目标 ∈
//   允许表（默认：从库 IP:5432 + 127.0.0.1/::1 回环）；其余 → 拒绝。
//   AF_UNIX 放行（本地 socket 无网络外泄面）。
// ============================================================================
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace supervisor {

struct ConnectRule {
    uint32_t addr_hostorder = 0;  // IPv4，host byte order
    uint16_t port = 0;            // 0 = 任意端口
    std::string note;
};

class ConnectProxy {
public:
    ConnectProxy() = default;
    ~ConnectProxy();
    ConnectProxy(const ConnectProxy&) = delete;
    ConnectProxy& operator=(const ConnectProxy&) = delete;

    void start();
    void stop();

    // 允许表（宿主配置；addRule 线程安全，运行中可追加）
    void addRule(const ConnectRule& r);
    void clearRules();

    // 收养一个沙箱的 notify fd（SCM_RIGHTS 收到的副本；本类接管所有权）
    void addClient(pid_t pid, int notify_fd, const std::string& plugin_id);
    void removeClient(const std::string& plugin_id);

    // 观测（管理页/验收用）
    long allowedCount() const { return allowed_.load(); }
    long deniedCount() const { return denied_.load(); }

private:
    struct Client {
        pid_t pid = -1;
        int fd = -1;
        std::string plugin_id;
    };

    void loop();
    void handleNotif(const Client& c, const void* notif_raw);
    bool checkSockaddr(pid_t pid, uint64_t args_ptr, uint64_t args_len,
                       bool& is_unix);

    std::thread th_;
    std::atomic<bool> run_{false};
    mutable std::mutex mu_;
    std::vector<Client> clients_;
    std::vector<ConnectRule> rules_;
    std::atomic<long> allowed_{0};
    std::atomic<long> denied_{0};
};

}  // namespace supervisor
