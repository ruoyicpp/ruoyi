// ============================================================================
// token.h — 宿主侧沙箱 Token 生成（契约 K04）
//
// Token = {plugin_id}:{gen}:{timestamp}:{nonce}:{hex(HMAC-SHA256(msg, secret))}
// msg   = "{plugin_id}|{gen}|{timestamp}|{nonce}"
//
// K04：每次 spawn 重新生成；新 Token 生成后旧 Token 立即失效
//      （沙箱侧只接受本次 spawn 下发的串，见 token_verifier.cc）。
// ============================================================================
#pragma once

#include <string>

namespace supervisor {

std::string makeSandboxToken(const std::string& plugin_id, long gen,
                             const std::string& secret);

}  // namespace supervisor
