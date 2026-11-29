// ============================================================================
// db_proto.h — 沙箱↔宿主 从库代理协议（契约 Z12-Z32 通道层）
//
// 传输：unix socketpair（跨 netns 有效，沙箱 NEWNET 不影响）。
// 帧格式（大端）：magic(4B 'RYDB'=0x52594442) | len(4B) | payload(JSON)
//
// 请求：{"op":"query|execute|begin|commit|rollback|ping","id":N,
//        "sql":"...","params":["..",..]}
// 响应：{"ok":bool,"id":N,"code":int,"msg":"..",
//        "cols":[..],"rows":[[..]],"affected":N,"truncated":bool}
// ============================================================================
#pragma once

#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace dbproto {

constexpr uint32_t kMagic = 0x52594442;  // 'RYDB'

inline void put32(std::string& out, uint32_t v) {
    uint32_t b = htonl(v);
    out.append(reinterpret_cast<const char*>(&b), 4);
}
inline bool get32(const char*& p, const char* end, uint32_t& v) {
    if (end - p < 4) return false;
    std::memcpy(&v, p, 4);
    v = ntohl(v);
    p += 4;
    return true;
}

// 编码一帧
inline std::string encodeFrame(const std::string& payload_json) {
    std::string out;
    out.reserve(8 + payload_json.size());
    put32(out, kMagic);
    put32(out, static_cast<uint32_t>(payload_json.size()));
    out += payload_json;
    return out;
}

// 从缓冲中提取完整帧；返回 true 时 frame=payload，已从 buf 移除。
// 数据不足返回 false；magic 错误返回 false 且清空 buf（协议错位=断开）。
inline bool takeFrame(std::string& buf, std::string& frame) {
    if (buf.size() < 8) return false;
    uint32_t magic = 0, len = 0;
    const char* p = buf.data();
    const char* end = p + buf.size();
    get32(p, end, magic);
    get32(p, end, len);
    if (magic != kMagic || len > (16u << 20)) {  // 16MB 上限防失控
        buf.clear();
        return false;
    }
    if (buf.size() < 8 + len) return false;
    frame.assign(buf.data() + 8, len);
    buf.erase(0, 8 + len);
    return true;
}

}  // namespace dbproto
