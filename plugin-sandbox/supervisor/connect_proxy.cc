// ============================================================================
// connect_proxy.cc — X04 connect 目标强校验应答端（见 .h 头注）
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "connect_proxy.h"

#include <arpa/inet.h>
#include <errno.h>
#include <linux/audit.h>
#include <linux/seccomp.h>
#include <netinet/in.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

#ifndef SECCOMP_USER_NOTIF_FLAG_CONTINUE
#define SECCOMP_USER_NOTIF_FLAG_CONTINUE (1UL << 0)
#endif
#ifndef SECCOMP_RET_USER_NOTIF
#define SECCOMP_RET_USER_NOTIF 0x7fc00000U
#endif

namespace supervisor {
namespace {

constexpr int kSyscallConnect = 42;  // x86_64

// sockaddr 族解析：返回 0=拒绝未知族，1=放行(UNIX/回环)，2=需规则匹配
// out：is_unix、af、addr_host(v4)、port_host
int parseSockaddr(const unsigned char* p, size_t len, bool& is_unix,
                  uint32_t& addr_host, uint16_t& port_host, int& af_out) {
    is_unix = false;
    addr_host = 0;
    port_host = 0;
    af_out = 0;
    if (len < 4) return 0;
    uint16_t fam;
    std::memcpy(&fam, p, 2);
    af_out = fam;
    if (fam == AF_UNIX) {
        is_unix = true;
        return 1;  // 本地 socket：无外联面，放行
    }
    if (fam == AF_INET && len >= 8) {
        uint16_t port_net;
        uint32_t addr_net;
        std::memcpy(&port_net, p + 2, 2);  // sin_port (network)
        std::memcpy(&addr_net, p + 4, 4);  // sin_addr (network)
        port_host = ntohs(port_net);
        addr_host = ntohl(addr_net);
        // 回环放行（沙箱 netns 仅 lo，回环无外泄面；插件自检/自调需要）
        if (addr_host == 0x7f000001u) return 1;
        return 2;  // 需规则匹配
    }
    if (fam == AF_INET6 && len >= 24) {
        // IPv6：仅放行 ::1 回环，其余拒绝（v6 规则暂不支持，fail-closed）
        unsigned char loopback[16] = {0};
        loopback[15] = 1;
        if (std::memcmp(p + 8, loopback, 16) == 0) return 1;
        return 0;
    }
    return 0;  // 未知族 → 拒绝
}

}  // namespace

ConnectProxy::~ConnectProxy() { stop(); }

void ConnectProxy::start() {
    bool expected = false;
    if (!run_.compare_exchange_strong(expected, true)) return;
    th_ = std::thread(&ConnectProxy::loop, this);
}

void ConnectProxy::stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& c : clients_) if (c.fd >= 0) ::close(c.fd);
    clients_.clear();
}

void ConnectProxy::addRule(const ConnectRule& r) {
    std::lock_guard<std::mutex> lk(mu_);
    rules_.push_back(r);
}

void ConnectProxy::clearRules() {
    std::lock_guard<std::mutex> lk(mu_);
    rules_.clear();
}

void ConnectProxy::addClient(pid_t pid, int notify_fd,
                             const std::string& plugin_id) {
    if (notify_fd < 0) return;
    std::lock_guard<std::mutex> lk(mu_);
    // 同 id 重复收养（理论不该发生）：先关旧 fd
    for (auto& c : clients_) {
        if (c.plugin_id == plugin_id && c.fd >= 0) ::close(c.fd);
    }
    clients_.push_back({pid, notify_fd, plugin_id});
}

void ConnectProxy::removeClient(const std::string& plugin_id) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = clients_.begin(); it != clients_.end();) {
        if (it->plugin_id == plugin_id) {
            if (it->fd >= 0) ::close(it->fd);
            it = clients_.erase(it);
        } else {
            ++it;
        }
    }
}

bool ConnectProxy::checkSockaddr(pid_t pid, uint64_t args_ptr,
                                 uint64_t args_len, bool& is_unix) {
    is_unix = false;
    // args[1]=sockaddr*, args[2]=addrlen；上限 128B 足够覆盖 v4/v6/unix
    unsigned char buf[128];
    size_t want = args_len > sizeof(buf) ? sizeof(buf)
                                         : static_cast<size_t>(args_len);
    if (want < 4) return false;
    struct iovec local{buf, want};
    struct iovec remote{reinterpret_cast<void*>(args_ptr), want};
    ssize_t n = ::process_vm_readv(pid, &local, 1, &remote, 1, 0);
    if (n < static_cast<ssize_t>(want)) return false;

    uint32_t addr_host = 0;
    uint16_t port_host = 0;
    int af = 0;
    int kind = parseSockaddr(buf, static_cast<size_t>(n), is_unix, addr_host,
                             port_host, af);
    if (kind == 1) return true;   // UNIX / 回环
    if (kind != 2) return false;  // 未知族/畸形 → 拒

    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& r : rules_) {
        if (r.addr_hostorder == addr_host &&
            (r.port == 0 || r.port == port_host))
            return true;
    }
    return false;
}

void ConnectProxy::handleNotif(const Client& c, const void* notif_raw) {
    const auto* n = static_cast<const struct seccomp_notif*>(notif_raw);
    struct seccomp_notif_resp resp;
    std::memset(&resp, 0, sizeof(resp));
    resp.id = n->id;

    bool allow = false;
    if (static_cast<int>(n->data.nr) == kSyscallConnect) {
        bool is_unix = false;
        allow = checkSockaddr(c.pid,
                              static_cast<uint64_t>(n->data.args[1]),
                              static_cast<uint64_t>(n->data.args[2]),
                              is_unix);
        if (!allow) {
            denied_.fetch_add(1);
            std::fprintf(stderr,
                         "[connect-proxy] DENY plugin=%s pid=%d "
                         "connect() target not in allowlist\n",
                         c.plugin_id.c_str(), c.pid);
            resp.error = -ECONNREFUSED;  // connect 返回 -1/ECONNREFUSED
        } else {
            allowed_.fetch_add(1);
        }
    } else {
        // 过滤器只把 connect 打成 USER_NOTIF；其余（理论不可达）放行
        allow = true;
    }
    if (allow) resp.flags = SECCOMP_USER_NOTIF_FLAG_CONTINUE;

    if (::ioctl(c.fd, SECCOMP_IOCTL_NOTIF_SEND, &resp) != 0) {
        // 子进程已死/响应过期：ENOENT 正常，忽略
        if (errno != ENOENT && errno != EAGAIN)
            std::fprintf(stderr,
                         "[connect-proxy] NOTIF_SEND plugin=%s: %s\n",
                         c.plugin_id.c_str(), std::strerror(errno));
    }
}

void ConnectProxy::loop() {
    while (run_) {
        std::vector<pollfd> pfds;
        std::vector<Client> snap;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (const auto& c : clients_) {
                if (c.fd >= 0) {
                    pfds.push_back({c.fd, POLLIN, 0});
                    snap.push_back(c);
                }
            }
        }
        if (pfds.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        int rc = ::poll(pfds.data(), pfds.size(), 200);
        if (rc <= 0) continue;
        for (size_t i = 0; i < pfds.size() && i < snap.size(); ++i) {
            if (!(pfds[i].revents & POLLIN)) continue;
            struct seccomp_notif n;
            std::memset(&n, 0, sizeof(n));
            if (::ioctl(snap[i].fd, SECCOMP_IOCTL_NOTIF_RECV, &n) != 0) {
                if (errno == EAGAIN) continue;
                // fd 失效（子进程退出后 fd 仍在属主手里其实不会 EIO；
                // 防御性摘除）
                continue;
            }
            handleNotif(snap[i], &n);
        }
    }
}

}  // namespace supervisor
