// ============================================================================
// token_verifier.h — 沙箱侧 Token 校验（契约 K05）
//
// Token 格式（与宿主 supervisor/token.cc 的 K04 生成侧严格对称）：
//   {plugin_id}:{gen}:{timestamp}:{nonce}:{hex(HMAC-SHA256(msg, secret))}
//   msg = "{plugin_id}|{gen}|{timestamp}|{nonce}"
//
// 校验内容：
//   1. 字段完整且 plugin_id / gen 与本沙箱一致（代际号参与校验，K05）
//   2. 用沙箱持有的 secret 重算 HMAC，常量时间比较（C16 防篡改）
//
// A03：沙箱进程内不出现 JWT / Bearer Token / 数据库密码，只认本 Token。
// ============================================================================
#pragma once

#include <string>

namespace sandbox {

class TokenVerifier {
public:
    // 从环境变量装载（宿主 posix_spawn 时注入）：
    //   RUOYI_SB_PLUGIN_ID / RUOYI_SB_GEN / RUOYI_SB_SECRET / RUOYI_SB_TOKEN
    // 返回 false 时 err 说明原因（沙箱应拒绝服务并退出）。
    bool loadFromEnv(std::string& err);

    // K05：校验请求头 X-Sandbox-Token。失败一律返回 false（沙箱回 401）。
    bool verify(const std::string& token) const;

    const std::string& pluginId() const { return plugin_id_; }
    long gen() const { return gen_; }

private:
    std::string plugin_id_;
    long gen_ = 0;
    std::string secret_;
    std::string expected_;  // 宿主下发的完整 token（spawn 时一次性生成，K04）
};

}  // namespace sandbox
