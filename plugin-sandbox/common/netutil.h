// ============================================================================
// netutil.h — socket 基础工具
// 契约锚点：
//   P03  fd3 端口回传（宿主读 2 字节 BE 端口，超时 5000ms）
//   P04  沙箱只绑 127.0.0.1，端口 bind(0) 内核分配（W09 / A06）
//   宿主监听 socket 必须 SOCK_CLOEXEC，防止沙箱子进程继承（07 文档第 2 步坑位）
// ============================================================================
#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>

namespace rynet {

inline bool setCloexec(int fd) {
    int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

inline void setTimeouts(int fd, int seconds) {
    struct timeval tv;
    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// 宿主监听：0.0.0.0:port（契约 A05 主进程 8080）
inline int makeListenSocket(const std::string& host, int port, std::string& err) {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        err = std::string("socket: ") + std::strerror(errno);
        return -1;
    }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        err = "invalid listen host: " + host;
        ::close(fd);
        return -1;
    }
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        err = std::string("bind ") + host + ":" + std::to_string(port) +
              ": " + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    if (::listen(fd, 128) < 0) {
        err = std::string("listen: ") + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    return fd;
}

// 沙箱监听：127.0.0.1 + bind(0)（契约 P04 / W09 / A06）
// 成功返回 fd 并通过 *out_port 输出内核分配的端口
inline int makeSandboxListenSocket(int* out_port, std::string& err) {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        err = std::string("socket: ") + std::strerror(errno);
        return -1;
    }
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = 0;  // bind(0)：端口由内核分配，禁止宿主预分配（A06）
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // 只绑 127.0.0.1（W09）
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        err = std::string("bind 127.0.0.1:0: ") + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    struct sockaddr_in actual;
    socklen_t len = sizeof(actual);
    if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&actual), &len) < 0) {
        err = std::string("getsockname: ") + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    if (::listen(fd, 64) < 0) {
        err = std::string("listen: ") + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    *out_port = ntohs(actual.sin_port);
    return fd;
}

// 带超时的阻塞式 connect（loopback 转发用）
inline int connectWithTimeout(const std::string& host, int port, int timeout_ms,
                              std::string& err) {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        err = std::string("socket: ") + std::strerror(errno);
        return -1;
    }
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        err = "invalid host: " + host;
        ::close(fd);
        return -1;
    }
    int flags = ::fcntl(fd, F_GETFL);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        err = std::string("connect: ") + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    if (rc != 0) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = ::poll(&pfd, 1, timeout_ms);
        if (rc <= 0) {
            err = rc == 0 ? "connect timeout" : std::string("poll: ") + std::strerror(errno);
            ::close(fd);
            return -1;
        }
        int soerr = 0;
        socklen_t slen = sizeof(soerr);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen);
        if (soerr != 0) {
            err = std::string("connect: ") + std::strerror(soerr);
            ::close(fd);
            return -1;
        }
    }
    ::fcntl(fd, F_SETFL, flags);  // 恢复阻塞模式
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return fd;
}

// 全量写（阻塞 + SO_SNDTIMEO 兜底）
inline bool writeFully(int fd, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += static_cast<size_t>(n);
    }
    return true;
}

// 读到 EOF 或达到 limit；返回 false 表示读错误（超时/连接断开）
inline bool readUntilClose(int fd, std::string& out, size_t limit) {
    char buf[8192];
    while (out.size() < limit) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n == 0) return true;
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        out.append(buf, static_cast<size_t>(n));
    }
    return true;
}

}  // namespace rynet
