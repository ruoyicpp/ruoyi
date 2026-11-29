// ============================================================================
// http_msg.h — 最小 HTTP/1.1 报文解析与序列化
// 宿主网关（8 worker）与沙箱（单线程）共用。
// 仅支持 Content-Length 定长 body（curl -d / 浏览器表单均满足），
// 不支持 chunked —— 契约未要求，留白不实现。
// ============================================================================
#pragma once

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "netutil.h"

namespace ryhttp {

struct Request {
    std::string method;
    std::string path;    // 不含查询串
    std::string query;   // 不含 '?'
    std::vector<std::pair<std::string, std::string>> headers;  // key 已小写化
    std::string body;

    std::string header(const std::string& name) const {
        std::string key = name;
        std::transform(key.begin(), key.end(), key.begin(), ::tolower);
        for (const auto& kv : headers) {
            if (kv.first == key) return kv.second;
        }
        return "";
    }
};

struct Response {
    int status = 200;
    std::string body;
    std::string content_type = "application/json; charset=utf-8";

    static Response json(int status, std::string body) {
        Response r;
        r.status = status;
        r.body = std::move(body);
        return r;
    }
};

inline const char* statusText(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        case 504: return "Gateway Timeout";
        default: return "OK";
    }
}

namespace detail {

inline bool readLine(const std::string& buf, size_t& pos, std::string& line) {
    size_t nl = buf.find("\r\n", pos);
    if (nl == std::string::npos) return false;
    line.assign(buf, pos, nl - pos);
    pos = nl + 2;
    return true;
}

}  // namespace detail

// 从 fd 读取一个完整请求。
// 失败返回 false：err 为 "timeout"/"parse"/"body_too_large" 等。
// 调用方应先对 fd 设置 SO_RCVTIMEO。
inline bool readRequest(int fd, Request& req, std::string& err,
                        size_t max_body = 16 * 1024 * 1024) {
    std::string buf;
    size_t header_end = std::string::npos;
    char chunk[4096];
    while (header_end == std::string::npos) {
        ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            err = (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) ? "timeout" : "closed";
            return false;
        }
        buf.append(chunk, static_cast<size_t>(n));
        header_end = buf.find("\r\n\r\n");
        if (buf.size() > 64 * 1024 && header_end == std::string::npos) {
            err = "headers_too_large";
            return false;
        }
    }

    size_t pos = 0;
    std::string line;
    if (!detail::readLine(buf, pos, line)) {
        err = "parse";
        return false;
    }
    // 请求行：METHOD SP TARGET SP VERSION
    size_t sp1 = line.find(' ');
    size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        err = "parse";
        return false;
    }
    req.method = line.substr(0, sp1);
    std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    size_t q = target.find('?');
    if (q == std::string::npos) {
        req.path = target;
    } else {
        req.path = target.substr(0, q);
        req.query = target.substr(q + 1);
    }

    // 头部
    size_t content_length = 0;
    while (true) {
        if (!detail::readLine(buf, pos, line)) {
            err = "parse";
            return false;
        }
        if (line.empty()) break;  // 空行 = 头部结束
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        std::string val = line.substr(colon + 1);
        std::transform(key.begin(), key.end(), key.begin(), ::tolower);
        size_t vs = val.find_first_not_of(" \t");
        if (vs != std::string::npos) val = val.substr(vs);
        size_t ve = val.find_last_not_of(" \t");
        if (ve != std::string::npos) val = val.substr(0, ve + 1);
        if (key == "content-length") {
            content_length = static_cast<size_t>(std::strtoull(val.c_str(), nullptr, 10));
        }
        req.headers.emplace_back(std::move(key), std::move(val));
    }

    if (content_length > max_body) {
        err = "body_too_large";
        return false;
    }

    // body：buf 中已有部分，剩余继续读
    req.body = buf.substr(pos);
    while (req.body.size() < content_length) {
        ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            err = (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) ? "timeout" : "closed";
            return false;
        }
        req.body.append(chunk, static_cast<size_t>(n));
    }
    if (req.body.size() > content_length) req.body.resize(content_length);
    return true;
}

inline std::string serializeResponse(const Response& resp) {
    std::string out;
    out.reserve(resp.body.size() + 256);
    out += "HTTP/1.1 ";
    out += std::to_string(resp.status);
    out += ' ';
    out += statusText(resp.status);
    out += "\r\nContent-Type: ";
    out += resp.content_type;
    out += "\r\nContent-Length: ";
    out += std::to_string(resp.body.size());
    out += "\r\nConnection: close\r\n\r\n";
    out += resp.body;
    return out;
}

inline bool writeResponse(int fd, const Response& resp) {
    std::string data = serializeResponse(resp);
    return rynet::writeFully(fd, data.data(), data.size());
}

}  // namespace ryhttp
