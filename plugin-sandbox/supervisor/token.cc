// ============================================================================
// token.cc — 宿主侧沙箱 Token 生成实现（契约 K04）
// ============================================================================
#include "token.h"

#include <ctime>

#include "../common/hmac.h"

namespace supervisor {

std::string makeSandboxToken(const std::string& plugin_id, long gen,
                             const std::string& secret) {
    std::string ts = std::to_string(std::time(nullptr));
    std::string nonce = rycrypto::randomHex(16);
    if (nonce.empty()) nonce = "00000000000000000000000000000000";  // RAND 失败兜底
    std::string msg = plugin_id + "|" + std::to_string(gen) + "|" + ts + "|" + nonce;
    std::string mac = rycrypto::hexEncode(rycrypto::hmacSha256(secret, msg));
    return plugin_id + ":" + std::to_string(gen) + ":" + ts + ":" + nonce + ":" + mac;
}

}  // namespace supervisor
