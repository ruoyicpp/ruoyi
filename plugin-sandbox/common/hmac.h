// ============================================================================
// hmac.h — HMAC-SHA256 / hex / base64url / 常量时间比较 / 随机数
// 用途：K04 沙箱 Token、K01 JWT HS256、C16 防篡改。
// 依赖：OpenSSL libcrypto。
// ============================================================================
#pragma once

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <cstdint>
#include <string>

namespace rycrypto {

inline std::string hmacSha256(const std::string& key, const std::string& data) {
    unsigned char md[EVP_MAX_MD_SIZE] = {0};
    unsigned int len = 0;
    HMAC(EVP_sha256(),
         key.data(), static_cast<int>(key.size()),
         reinterpret_cast<const unsigned char*>(data.data()), data.size(),
         md, &len);
    return std::string(reinterpret_cast<char*>(md), len);
}

inline std::string hexEncode(const std::string& bin) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(bin.size() * 2);
    for (unsigned char c : bin) {
        out += digits[c >> 4];
        out += digits[c & 0x0F];
    }
    return out;
}

// 常量时间比较（防时序侧信道，C16 Token 校验必须用）
inline bool constTimeEq(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

// base64url（无填充），JWT 专用
inline std::string base64UrlEncode(const std::string& bin) {
    static const char* tbl =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    size_t i = 0;
    while (i + 3 <= bin.size()) {
        uint32_t v = (static_cast<unsigned char>(bin[i]) << 16) |
                     (static_cast<unsigned char>(bin[i + 1]) << 8) |
                     static_cast<unsigned char>(bin[i + 2]);
        out += tbl[(v >> 18) & 63];
        out += tbl[(v >> 12) & 63];
        out += tbl[(v >> 6) & 63];
        out += tbl[v & 63];
        i += 3;
    }
    size_t rem = bin.size() - i;
    if (rem == 1) {
        uint32_t v = static_cast<unsigned char>(bin[i]) << 16;
        out += tbl[(v >> 18) & 63];
        out += tbl[(v >> 12) & 63];
    } else if (rem == 2) {
        uint32_t v = (static_cast<unsigned char>(bin[i]) << 16) |
                     (static_cast<unsigned char>(bin[i + 1]) << 8);
        out += tbl[(v >> 18) & 63];
        out += tbl[(v >> 12) & 63];
        out += tbl[(v >> 6) & 63];
    }
    return out;
}

inline bool base64UrlDecode(const std::string& in, std::string& out) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '-') return 62;
        if (c == '_') return 63;
        return -1;
    };
    out.clear();
    uint32_t buf = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=') break;  // 容忍填充
        int v = val(c);
        if (v < 0) return false;
        buf = (buf << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((buf >> bits) & 0xFF);
        }
    }
    return true;
}

// 加密安全随机 hex（nonce 用），失败返回空串
inline std::string randomHex(size_t nbytes) {
    std::string bin;
    bin.resize(nbytes);
    if (RAND_bytes(reinterpret_cast<unsigned char*>(&bin[0]),
                   static_cast<int>(nbytes)) != 1) {
        return "";
    }
    return hexEncode(bin);
}

}  // namespace rycrypto
