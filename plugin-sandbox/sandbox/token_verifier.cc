// ============================================================================
// token_verifier.cc — 沙箱侧 Token 校验实现（契约 K05）
// ============================================================================
#include "token_verifier.h"

#include <cstdlib>
#include <ctime>

#include "../common/hmac.h"

namespace sandbox {

namespace {

// 拆分 "pid:gen:ts:nonce:hexmac" 为 5 段
bool splitToken(const std::string& t, std::string parts[5]) {
    size_t start = 0;
    for (int i = 0; i < 5; ++i) {
        size_t colon = t.find(':', start);
        if (i < 4) {
            if (colon == std::string::npos) return false;
            parts[i] = t.substr(start, colon - start);
            start = colon + 1;
        } else {
            parts[i] = t.substr(start);
        }
    }
    return !parts[4].empty();
}

}  // namespace

bool TokenVerifier::loadFromEnv(std::string& err) {
    const char* id = std::getenv("RUOYI_SB_PLUGIN_ID");
    const char* gen = std::getenv("RUOYI_SB_GEN");
    const char* secret = std::getenv("RUOYI_SB_SECRET");
    const char* token = std::getenv("RUOYI_SB_TOKEN");
    if (id == nullptr || gen == nullptr || secret == nullptr || token == nullptr) {
        err = "missing RUOYI_SB_PLUGIN_ID/GEN/SECRET/TOKEN env";
        return false;
    }
    plugin_id_ = id;
    gen_ = std::strtol(gen, nullptr, 10);
    secret_ = secret;
    expected_ = token;
    return true;
}

bool TokenVerifier::verify(const std::string& token) const {
    if (token.empty() || expected_.empty()) return false;

    // K04：每次 spawn 重新生成，新 Token 生成后旧 Token 立即失效。
    // 与本次 spawn 下发的 token 常量时间比较，保证“一次性”语义
    // （同 gen 下宿主若重发 token，旧串立即作废）。
    if (!rycrypto::constTimeEq(token, expected_)) return false;

    std::string parts[5];
    if (!splitToken(token, parts)) return false;

    // K05：代际号 gen 参与校验 —— 旧代际的 token 一律拒绝
    if (parts[0] != plugin_id_) return false;
    if (parts[1] != std::to_string(gen_)) return false;

    // K05：重算 HMAC 签名并常量时间比较（双重校验，防止下发串本身被构造）
    std::string msg = parts[0] + "|" + parts[1] + "|" + parts[2] + "|" + parts[3];
    std::string mac = rycrypto::hexEncode(rycrypto::hmacSha256(secret_, msg));
    if (!rycrypto::constTimeEq(mac, parts[4])) return false;

    // FT-CHAOS-05：时钟斜率窗 ±60s —— 只拒"未来超过 60s"的 token
    // （NTP 跳变/重放防护）；不过期下限——代际号已保证旧 token
    // 失效，token 生命周期 = 沙箱生命周期，不能按墙钟过期
    long ts = std::strtol(parts[2].c_str(), nullptr, 10);
    if (ts > std::time(nullptr) + 60) return false;
    return true;
}

}  // namespace sandbox
