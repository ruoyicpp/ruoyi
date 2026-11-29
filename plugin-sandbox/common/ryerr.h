// ============================================================================
// ryerr.h — RYP2 报错信封编解码（契约 Q01-Q05）
//
// 二进制布局（Q02，大端）：
//   magic(4B 'RYP2' = 0x52595032) | ver(1B) | code(2B) | flags(1B)
//   | trace_id(16B) | payload_len(4B) | payload(JSON, UTF-8)
//
// 错误码分类（Q03）：
//   1xxx 插件错（插件错误率）  2xxx 平台错（宿主 SLO）  5xxx 数据面错
// Q05：禁止裸字符串报错 —— 所有对外错误必须走本信封或 JSONL 日志。
// ============================================================================
#pragma once

#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace ryerr {

constexpr uint32_t kMagic = 0x52595032;  // 'RYP2'
constexpr uint8_t kVersion = 1;

// Q04 错误码（常用子集；未列出的按分类段使用）
enum Code : uint16_t {
    kOk = 0,
    kPluginHandler = 1001,   // handler 业务错
    kPluginBadArg = 1002,    // 入参非法
    kPluginTimeout = 1003,   // 超时
    kPluginNotRunning = 1004,// 状态非 Running
    kSpawnFail = 2001,       // spawn 失败
    kFd3Timeout = 2002,      // fd3 超时
    kRegistryRace = 2003,    // registry 竞态
    kWatchdogMiss = 2004,    // watchdog 丢心跳
    kSqlTooLarge = 5101,     // SQL 超 64KB
    kDdlRejected = 5102,     // DDL/越前缀被拦
    kDsnInPackage = 5103,    // 包内带 DSN
    kDbTimeout = 5201,       // 从库连接/查询超时
    kDbTruncated = 5202,     // 行数超限截断
    kDbRowsRollback = 5203,  // 影响行超 100 已回滚
};

inline void put16(std::string& out, uint16_t v) {
    uint16_t b = htons(v);
    out.append(reinterpret_cast<const char*>(&b), 2);
}
inline void put32(std::string& out, uint32_t v) {
    uint32_t b = htonl(v);
    out.append(reinterpret_cast<const char*>(&b), 4);
}
inline bool get16(const char*& p, const char* end, uint16_t& v) {
    if (end - p < 2) return false;
    std::memcpy(&v, p, 2);
    v = ntohs(v);
    p += 2;
    return true;
}
inline bool get32(const char*& p, const char* end, uint32_t& v) {
    if (end - p < 4) return false;
    std::memcpy(&v, p, 4);
    v = ntohl(v);
    p += 4;
    return true;
}

// 编码：trace_id 取前 16 字节（不足补 0，超出截断）
inline std::string encode(uint16_t code, uint8_t flags,
                          const std::string& trace_id,
                          const std::string& payload_json) {
    std::string out;
    out.reserve(27 + payload_json.size());
    put32(out, kMagic);
    out.push_back(static_cast<char>(kVersion));
    put16(out, code);
    out.push_back(static_cast<char>(flags));
    char tid[16];
    std::memset(tid, 0, sizeof(tid));
    std::memcpy(tid, trace_id.data(),
                trace_id.size() < 16 ? trace_id.size() : 16);
    out.append(tid, 16);
    put32(out, static_cast<uint32_t>(payload_json.size()));
    out += payload_json;
    return out;
}

struct Envelope {
    uint8_t ver = 0;
    uint16_t code = 0;
    uint8_t flags = 0;
    std::string trace_id;   // 16B 原始字节（可能含 \0，按 string 存）
    std::string payload;    // JSON
};

// 解码；数据不足/魔数不符返回 false
inline bool decode(const std::string& buf, Envelope& env) {
    const char* p = buf.data();
    const char* end = p + buf.size();
    uint32_t magic = 0;
    if (!get32(p, end, magic) || magic != kMagic) return false;
    if (end - p < 1) return false;
    env.ver = static_cast<uint8_t>(*p++);
    if (!get16(p, end, env.code)) return false;
    if (end - p < 1) return false;
    env.flags = static_cast<uint8_t>(*p++);
    if (end - p < 16) return false;
    env.trace_id.assign(p, 16);
    p += 16;
    uint32_t plen = 0;
    if (!get32(p, end, plen)) return false;
    if (static_cast<size_t>(end - p) < plen) return false;
    env.payload.assign(p, plen);
    return true;
}

// 便捷：错误码 → 分类段（Q03）
inline int errorClass(uint16_t code) {
    if (code >= 1000 && code < 2000) return 1;  // 插件错
    if (code >= 2000 && code < 5000) return 2;  // 平台错
    return 3;                                    // 数据面错
}

}  // namespace ryerr
