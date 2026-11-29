// ============================================================================
// ruoyi_sandbox.cc — 公共 API 实现（runSandbox 委托 + K03 转发）
// ============================================================================
#ifdef __linux__

#include "ruoyi_sandbox.h"

#include <unistd.h>

#include <algorithm>
#include <cstdlib>

#include "common/hmac.h"
#include "common/netutil.h"
#include "sandbox/sandbox.h"

namespace ruoyi_sandbox {

int runSandbox() { return sandbox::runSandbox(); }

namespace {

// 解析沙箱回应：状态行 / Content-Type / body（Connection: close 语义）
bool parseSandboxResponse(const std::string& raw, int* status,
                          std::string* content_type, std::string* body) {
    size_t hend = raw.find("\r\n\r\n");
    if (hend == std::string::npos) return false;
    size_t sp1 = raw.find(' ');
    if (sp1 == std::string::npos || sp1 > hend) return false;
    *status = std::atoi(raw.c_str() + sp1 + 1);
    if (*status <= 0) return false;

    std::string head = raw.substr(0, hend);
    size_t pos = head.find("\r\n");
    pos = (pos == std::string::npos) ? 0 : pos + 2;
    while (pos < head.size()) {
        size_t nl = head.find("\r\n", pos);
        std::string line =
            head.substr(pos, (nl == std::string::npos ? head.size() : nl) - pos);
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string key = line.substr(0, colon);
            std::transform(key.begin(), key.end(), key.begin(), ::tolower);
            std::string val = line.substr(colon + 1);
            size_t vs = val.find_first_not_of(" \t");
            if (vs != std::string::npos) val = val.substr(vs);
            if (key == "content-type") *content_type = val;
        }
        if (nl == std::string::npos) break;
        pos = nl + 2;
    }
    *body = raw.substr(hend + 4);
    return true;
}

}  // namespace

ForwardResult forwardToPlugin(supervisor::SandboxManager& mgr,
                              const std::string& plugin_id,
                              const std::string& method, const std::string& path,
                              const std::string& query, const std::string& body,
                              const std::string& content_type,
                              const std::string& uid, const std::string& roles,
                              const std::string& dept, std::string trace_id) {
    ForwardResult res;

    // V04：先构造无租约 guard，获取快照和计数必须在同一锁内完成。
    struct InflightGuard {
        supervisor::SandboxManager* m;
        const std::string& id;
        long gen = 0;
        bool acquired = false;
        ~InflightGuard() {
            if (acquired) m->releaseInflight(id, gen);
        }
    } guard{&mgr, plugin_id};
    int port = 0;
    std::string sandbox_token;
    if (!mgr.acquireRunning(plugin_id, &port, &sandbox_token, &guard.gen)) {
        res.status = 503;
        res.body = "{\"code\":1004,\"msg\":\"plugin not running\"}";
        return res;
    }
    guard.acquired = true;

    // C18：包体边界——超 manifest.resources.max_body_mb（默认8/hard64）
    // → 宿主侧直接 413，不进沙箱（沙箱日志 0 行，G4）
    if (body.size() > mgr.maxBodyBytes(plugin_id)) {
        res.status = 413;
        res.body = "{\"code\":1005,\"msg\":\"request body too large\"}";
        return res;
    }

    if (trace_id.empty()) trace_id = rycrypto::randomHex(8);

    // ---- 连接沙箱（127.0.0.1:随机端口，3s 超时）----
    std::string ferr;
    int sfd = rynet::connectWithTimeout("127.0.0.1", port, 3000, ferr);
    if (sfd < 0) {
        res.status = 502;
        res.body = "{\"code\":2001,\"msg\":\"sandbox unreachable: " + ferr + "\"}";
        return res;
    }
    // C19：网关熔断 5s——超时只回 504(code=1003)，绝不 kill 沙箱
    // （FIG-2 ★3：同沙箱其他在途请求不能被误杀）
    rynet::setTimeouts(sfd, 5);

    // ---- K03：剥离原始 JWT，注入身份头 + X-Sandbox-Token，转发 ----
    std::string out;
    out.reserve(body.size() + 512);
    out += method + " " + path;
    if (!query.empty()) out += "?" + query;
    out += " HTTP/1.1\r\n";
    out += "Host: 127.0.0.1\r\n";
    out += "Content-Type: " +
           (content_type.empty() ? std::string("application/json") : content_type) +
           "\r\n";
    out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += "X-Ruoyi-Uid: " + uid + "\r\n";
    out += "X-Ruoyi-Roles: " + roles + "\r\n";
    out += "X-Ruoyi-Dept: " + dept + "\r\n";
    out += "X-Sandbox-Token: " + sandbox_token + "\r\n";
    out += "X-Trace-Id: " + trace_id + "\r\n";
    out += "Connection: close\r\n\r\n";
    out += body;
    // 注意：主程序的 Authorization(JWT) 绝不转发（K03 / A03 / W03）

    if (!rynet::writeFully(sfd, out.data(), out.size())) {
        ::close(sfd);
        res.status = 502;
        res.body = "{\"code\":2001,\"msg\":\"sandbox write failed\"}";
        return res;
    }

    std::string raw;
    if (!rynet::readUntilClose(sfd, raw, 32 * 1024 * 1024)) {
        ::close(sfd);
        res.status = 504;
        res.body = "{\"code\":1003,\"msg\":\"gateway timeout\"}";
        return res;
    }
    ::close(sfd);

    int status = 502;
    std::string resp_ctype = "application/json; charset=utf-8";
    std::string rbody;
    if (!parseSandboxResponse(raw, &status, &resp_ctype, &rbody)) {
        res.status = 502;
        res.body = "{\"code\":2002,\"msg\":\"bad sandbox response\"}";
        return res;
    }
    res.status = status;
    res.body = std::move(rbody);
    res.content_type = std::move(resp_ctype);
    return res;
}

}  // namespace ruoyi_sandbox

#endif  // __linux__
